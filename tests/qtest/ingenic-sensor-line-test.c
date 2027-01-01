/*
 * QTest testcases for the GC4023's line rate on a T41: the PLL registers
 * 0x061d and 0x061e its driver's table writes tell the table, and with the
 * frame length (0x0340) the frame rate the sensor streams at. Thingino's 30
 * fps table (0x22, 0x78) runs 45000 lines a second whatever the frame
 * length, the unpatched mode 0's (0x21, 0x50) 37500, mode 1's (0x21, 0x6c)
 * 50625, the 20 fps one's (0x21, 0x60) 45000. Other parts' GC4023 keep
 * 45000 whatever the PLL registers (a T20's, here).
 *
 * And the CV2005's frame rate on a T33: the frame length (VMAX 0x301d:0x301c)
 * over the line rate its PLL registers and line length (HMAX 0x3021:0x3020)
 * give, 54360 lines a second at HMAX 1242 whatever the frame length: 15 fps
 * at VMAX 3624, the driver's mode, and what its set_fps writes for another.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include <math.h>
#include "libqtest.h"
#include "qobject/qdict.h"

#define ISP             0x13300000
#define CPM_CLKGR0      0x10000020
#define CPM_CIMCDR      0x10000090
#define I2C0            0x10050000
#define SECONDS         4

static void write_reg(QTestState *qts, unsigned reg_bytes, uint16_t reg,
                      uint8_t val)
{
    if (reg_bytes > 1) {
        qtest_writel(qts, I2C0 + 0x10, reg >> 8);
    }
    qtest_writel(qts, I2C0 + 0x10, reg & 0xff);
    qtest_writel(qts, I2C0 + 0x10, 0x200 | val);
}

typedef struct {
    uint16_t reg;
    uint8_t val;
} Write;

/* The VIC's start; a T32's and T33's control register is 0x10 into it */
static uint32_t vic_start(const char *machine)
{
    return !strcmp(machine, "ingenic-t20") ? 0 :
           !strcmp(machine, "ingenic-t32") ||
           !strcmp(machine, "ingenic-t33") ? 0x80010 :
           !strcmp(machine, "ingenic-t21") ? 0x10000 :
           !strcmp(machine, "ingenic-t23") || !strcmp(machine, "ingenic-t31") ?
           0xe0000 : 0x80000;
}

/* A machine with the sensor, the guest's VIC started after @w is written */
static QTestState *sensor_up(const char *machine, const char *model,
                             uint8_t addr, unsigned reg_bytes, const Write *w,
                             unsigned n_w, unsigned fps)
{
    QTestState *qts = qtest_initf("-machine %s -device image-sensor,"
                                  "mclk-gate=off,id=sens,model=%s,"
                                  "bus=i2c0,motion=off,fps=%u", machine, model,
                                  fps);

    qtest_writel(qts, CPM_CLKGR0, 0);
    qtest_writel(qts, CPM_CIMCDR, 0);
    if (!strcmp(machine, "ingenic-t20")) {
        qtest_writel(qts, ISP + 0x80000 + 0x10, 64);
        qtest_writel(qts, ISP + 0x80000 + 0x14, 64);
        qtest_writel(qts, ISP + 0x80000 + 0xb00, 13 | 1 << 9);
        qtest_writel(qts, ISP + 0x80000 + 0xb04, 64 << 16 | 64);
        qtest_writel(qts, ISP + 0x80000 + 0xb08, 0x400000);
        qtest_writel(qts, ISP + 0x80000 + 0xb20, 64);
        qtest_writel(qts, ISP + 0x80000 + 0xb24, 2);
    } else {
        qtest_writel(qts, ISP + 0x4, 128 << 16 | 64);
    }
    qtest_writel(qts, I2C0 + 0x6c, 0);
    qtest_writel(qts, I2C0 + 0x04, addr);
    qtest_writel(qts, I2C0 + 0x6c, 1);
    for (unsigned i = 0; i < n_w; i++) {
        write_reg(qts, reg_bytes, w[i].reg, w[i].val);
    }
    qtest_writel(qts, ISP + vic_start(machine), 1);
    return qts;
}

static uint64_t frames_now(QTestState *qts)
{
    QDict *rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': {"
                           "'path': '/machine/peripheral/sens', "
                           "'property': 'frames'}}");
    uint64_t n = qdict_get_int(rsp, "return");

    qobject_unref(rsp);
    return n;
}

/* The frames of the next @secs seconds */
static uint64_t frames_in(QTestState *qts, unsigned secs)
{
    uint64_t n = frames_now(qts);

    qtest_clock_step(qts, secs * 1000000000ll);
    return frames_now(qts) - n;
}

/*
 * Frames the sensor sends in SECONDS, @w written first, with the "fps"
 * property @fps (0: not given)
 */
static uint64_t frames_fps(const char *machine, const char *model,
                           uint8_t addr, unsigned reg_bytes, const Write *w,
                           unsigned n_w, unsigned fps)
{
    QTestState *qts = sensor_up(machine, model, addr, reg_bytes, w, n_w, fps);
    uint64_t n;

    qtest_clock_step(qts, 100000000);
    n = frames_in(qts, SECONDS);
    qtest_quit(qts);
    return n;
}

static uint64_t frames_of(const char *machine, const char *model, uint8_t addr,
                          unsigned reg_bytes, const Write *w, unsigned n_w)
{
    return frames_fps(machine, model, addr, reg_bytes, w, n_w, 0);
}

static uint64_t frames(const char *machine, uint8_t pll1, uint8_t pll2,
                       uint16_t vts, unsigned fps)
{
    const Write w[] = {
        { 0x061d, pll1 }, { 0x061e, pll2 }, { 0x0342, 0x04 }, { 0x0343, 0xb0 },
        { 0x0340, vts >> 8 }, { 0x0341, vts & 0xff },
    };

    return frames_fps(machine, "gc4023", 0x29, 2, w, ARRAY_SIZE(w), fps);
}

/* The frame rate stops at @max (0: 30) fps, which the mode's row allows */
static void check_max(const char *machine, uint8_t pll1, uint8_t pll2,
                      uint16_t vts, unsigned rate, unsigned max)
{
    double want = MIN((double)rate / vts, max ?: 30) * SECONDS;
    uint64_t got = frames(machine, pll1, pll2, vts, 0);

    g_test_message("%s %02x %02x vts %u: %" PRIu64 " frames, want %.0f",
                   machine, pll1, pll2, vts, got, want);
    g_assert_cmpfloat(fabs(got - want), <=, 1.5 + want / 100);
}

static void check(const char *machine, uint8_t pll1, uint8_t pll2,
                  uint16_t vts, unsigned rate)
{
    check_max(machine, pll1, pll2, vts, rate, 0);
}

static void test_t41(void)
{
    /* thingino's 30 fps table: the rate stays over the frame length */
    check("ingenic-t41", 0x22, 0x78, 1500, 45000);
    check("ingenic-t41", 0x22, 0x78, 1800, 45000);
    check("ingenic-t41", 0x22, 0x78, 3000, 45000);
    /* the driver's own, unpatched */
    check("ingenic-t41", 0x21, 0x50, 1875, 37500);
    check("ingenic-t41", 0x21, 0x6c, 2025, 50625);
    check("ingenic-t41", 0x21, 0x60, 2250, 45000);
    check("ingenic-t41", 0x21, 0x60, 3000, 45000);
    /* above 30: the 120 fps mode's row lets it to 60, thingino's table's not */
    check_max("ingenic-t41", 0x21, 0x60, 750, 45000, 60);
    check_max("ingenic-t41", 0x21, 0x60, 375, 45000, 60);
    check("ingenic-t41", 0x22, 0x78, 750, 45000);
    /* an "fps" given replaces the row's limit, and is one itself */
    g_assert_cmpfloat(fabs((double)frames("ingenic-t41", 0x21, 0x60, 375,
                                          120) - 120 * SECONDS), <=, 6);
    g_assert_cmpfloat(fabs((double)frames("ingenic-t41", 0x21, 0x60, 375,
                                          90) - 90 * SECONDS), <=, 5);
}

static void test_other_parts(void)
{
    check("ingenic-t20", 0x22, 0x78, 1500, 45000);
    check("ingenic-t20", 0x21, 0x50, 1500, 45000);
}

/* The CV2005's init table's PLL and HMAX, then VMAX as the guest sets it */
static void check_cv2005(uint8_t pll, uint16_t hts, uint16_t vts, double want)
{
    const Write w[] = {
        { 0x3808, pll }, { 0x380a, 0x02 },
        { 0x3021, hts >> 8 }, { 0x3020, hts & 0xff },
        { 0x301d, vts >> 8 }, { 0x301c, vts & 0xff },
    };
    uint64_t got = frames_of("ingenic-t33", "cv2005", 0x35, 2, w,
                             ARRAY_SIZE(w));

    g_test_message("cv2005 pll %02x hts %u vts %u: %" PRIu64 " frames, want "
                   "%.0f", pll, hts, vts, got, want * SECONDS);
    g_assert_cmpfloat(fabs(got - want * SECONDS), <=, 1.5);
}

static void test_cv2005(void)
{
    /* the driver's mode: HMAX 1242, VMAX 3624, 15 fps */
    check_cv2005(0x64, 1242, 3624, 15);
    /* set_fps keeps sclk = HMAX x VMAX x 15: VMAX 3624 * 15 / fps */
    check_cv2005(0x64, 1242, 1812, 30);
    check_cv2005(0x64, 1242, 7248, 7.5);
    /* the line rate follows the line length: twice HMAX, half the lines */
    check_cv2005(0x64, 2484, 3624, 7.5);
    /* the T33 demo firmware's table: HMAX 1106, VMAX 1320 is 25 fps */
    check_cv2005(0x49, 1106, 1320, 25);
    check_cv2005(0x49, 1106, 2640, 12.5);
    check_cv2005(0x49, 1106, 3960, 25.0 / 3);
    /* another PLL is none of the driver's: the "fps" property's 30 stands */
    check_cv2005(0x65, 1242, 3624, 30);
}

/*
 * The models whose frame rate follows the frame length and line length of
 * their drivers' init tables: the registers (high byte first), the values
 * the table writes and the fps they give
 */
typedef struct {
    const char *model, *machine;
    uint8_t addr, reg_bytes;
    uint16_t hts_reg[2], vts_reg[2];
    uint16_t hts, vts;
    double fps;
    bool stream_on;             /* streams while 0x0100 is set */
    Write sig[10];              /* the registers that tell the mode, 0 ends */
    bool no_x2;                 /* the line length is not what scales it */
    bool via;                   /* the frame length goes by 0xc0 to 0xc3 */
    bool lo_only;               /* only the frame length's low byte */
    unsigned max_fps;           /* the row's set for this, 0: 30 */
} Row;

static const Row rows[] = {
    { "sc1a4t", "ingenic-t23", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 1600, 3000, 15, true },
    { "sc2232", "ingenic-t21", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 2080, 1500, 25, true },
    { "sc2235", "ingenic-t23", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 2250, 1440, 25, true },
    { "sc2235", "ingenic-t31", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 2250, 1440, 25, true },
    { "sc223a", "ingenic-t31", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 2250, 1440, 25, true },
    { "sc223a", "ingenic-t40", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 2250, 1440, 25, true },
    { "sc2310", "ingenic-t20", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 1125, 1440, 25, true },
    { "sc2310", "ingenic-t23", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 1100, 1125, 30, true },
    { "sc2310", "ingenic-t31", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 1125, 1440, 25, true },
    { "sc2310", "ingenic-t40", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 1125, 1440, 25, true },
    { "sc2331", "ingenic-t23", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 2124, 1130, 30, true },
    { "sc2331", "ingenic-t40", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 2124, 1130, 30, true },
    { "sc301iot", "ingenic-t23", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 1125, 1920, 25, true },
    { "sc301iot", "ingenic-t31", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 1125, 1920, 25, true },
    { "sc5235", "ingenic-t20", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 1500, 2666, 15, true },
    { "sc5235", "ingenic-t23", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 1500, 2666, 15, true },
    { "sc5235", "ingenic-t40", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 1500, 2666, 15, true },
    { "sc835hai", "ingenic-t41", 0x30, 2,
      { 0x320c, 0x320d }, { 0x320e, 0x320f }, 2100, 2400, 25, true },
    { "jxf37", "ingenic-t23", 0x40, 1, { 0x21, 0x20 }, { 0x23, 0x22 },
      1280, 1350, 25 },
    { "jxf37", "ingenic-t31", 0x40, 1, { 0x21, 0x20 }, { 0x23, 0x22 },
      1280, 1350, 25 },
    { "jxf37", "ingenic-t40", 0x40, 1, { 0x21, 0x20 }, { 0x23, 0x22 },
      1280, 1350, 25 },
    { "jxk04", "ingenic-t40", 0x40, 1, { 0x21, 0x20 }, { 0x23, 0x22 },
      800, 1500, 15 },
    { "jxq03", "ingenic-t23", 0x40, 1, { 0x21, 0x20 }, { 0x23, 0x22 },
      900, 1600, 25 },
    { "jxq03", "ingenic-t31", 0x40, 1, { 0x21, 0x20 }, { 0x23, 0x22 },
      900, 1600, 25 },
    { "jxq03", "ingenic-t40", 0x40, 1, { 0x21, 0x20 }, { 0x23, 0x22 },
      900, 1600, 25 },
    { "jxq03p", "ingenic-t23", 0x40, 1, { 0x21, 0x20 }, { 0x23, 0x22 },
      900, 1600, 25 },
    { "jxq03p", "ingenic-t31", 0x40, 1, { 0x21, 0x20 }, { 0x23, 0x22 },
      900, 1600, 25 },
    { "cv8001", "ingenic-t40", 0x35, 2, { 0x302d, 0x302c }, { 0x3029, 0x3028 },
      608, 6604, 20 },
    { "ov2710", "ingenic-t20", 0x36, 2, { 0x380c, 0x380d }, { 0x380e, 0x380f },
      2420, 1324, 25 },
    /*
     * GC4653: 144 MHz over the line length (2 pixels to a count): 48000
     * lines a second at 1500, the T31's 1600 lines are 30 fps, the T40's and
     * T41's 1920 are 25, the T23's 1800 at 1600 (45000) 25; the T32's and
     * T33's 72 MHz table 1500 lines at 1600
     */
    { "gc4653", "ingenic-t31", 0x29, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      1500, 1600, 30, false,
      .sig = { { 0x324, 0xc8 }, { 0x326, 0x60 }, { 0x336, 0x60 } } },
    { "gc4653", "ingenic-t40", 0x29, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      1500, 1920, 25, false,
      .sig = { { 0x324, 0xc8 }, { 0x326, 0x60 }, { 0x336, 0x60 } } },
    { "gc4653", "ingenic-t41", 0x29, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      1500, 1920, 25, false,
      .sig = { { 0x324, 0xc8 }, { 0x326, 0x60 }, { 0x336, 0x60 } } },
    { "gc4653", "ingenic-t23", 0x29, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      1600, 1800, 25, false,
      .sig = { { 0x324, 0xc8 }, { 0x326, 0x60 }, { 0x336, 0x60 } } },
    /* the T31 driver's 1080p (72 MHz over 1250) and 720p (96000 at 1501) 60 */
    { "gc4653", "ingenic-t31", 0x29, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      1250, 1200, 60, false, .max_fps = 60,
      .sig = { { 0x324, 0xd0 }, { 0x326, 0x87 }, { 0x335, 0x51 },
          { 0x336, 0x87 } } },
    { "gc4653", "ingenic-t31", 0x29, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      1600, 1488, 60.52, false, .max_fps = 60,
      .sig = { { 0x324, 0xc8 }, { 0x326, 0x60 }, { 0x335, 0x55 },
          { 0x336, 0x60 } } },
    { "gc4653", "ingenic-t32", 0x29, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      1600, 1500, 30, false,
      .sig = { { 0x324, 0xc8 }, { 0x326, 0x6c }, { 0x336, 0x6c } } },
    { "gc4653", "ingenic-t33", 0x29, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      1600, 1500, 30, false,
      .sig = { { 0x324, 0xc8 }, { 0x326, 0x6c }, { 0x336, 0x6c } } },
    /*
     * GC5613: 52500 lines a second at 1200 on the 30 fps tables (1750 lines)
     * and the T32's 25 fps one (2100), the T33's default 25 fps table 46675
     * (1867), the T32's 20 fps table 35000 at 900 (1750)
     */
    { "gc5613", "ingenic-t32", 0x31, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      1200, 1750, 30, true, .sig = { { 0x99, 0x16 } } },
    { "gc5613", "ingenic-t32", 0x31, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      1200, 2100, 25, true, .sig = { { 0x99, 0x04 } } },
    { "gc5613", "ingenic-t32", 0x31, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      900, 1750, 20, true, .sig = { { 0x99, 0x16 } }, .no_x2 = true },
    { "gc5613", "ingenic-t33", 0x31, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      1200, 1867, 25, true, .sig = { { 0x99, 0x1a } }, .no_x2 = true },
    { "gc5613", "ingenic-t33", 0x31, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      1200, 1750, 30, true, .sig = { { 0x99, 0x04 } }, .no_x2 = true },
    { "gc5613", "ingenic-t41", 0x31, 2, { 0x342, 0x343 }, { 0x340, 0x341 },
      1200, 1750, 30, true },
    /* SC3336 on the T23: the 45 fps table (74.25 MHz) and the 30 fps one */
    { "sc3336", "ingenic-t23", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1250, 1320, 45, true, .max_fps = 45,
      .sig = { { 0x36e9, 0x51 }, { 0x36ea, 0x4b }, { 0x36eb, 0x0c },
          { 0x36ec, 0x0c } } },
    { "sc3336", "ingenic-t23", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1250, 1320, 30, true,
      .sig = { { 0x36e9, 0x53 }, { 0x36ea, 0x0b }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c } } },
    /* IMX307: HMAX 4400 at FRSEL 2 is 30 fps, the 60 fps crop mode's 2200 */
    { "imx307", "ingenic-t40", 0x1a, 2, { 0x301d, 0x301c }, { 0x3019, 0x3018 },
      4400, 1125, 30, false,
      .sig = { { 0x3009, 0x12 }, { 0x3007, 0x00 }, { 0x3000, 0 } } },
    { "imx307", "ingenic-t40", 0x1a, 2, { 0x301d, 0x301c }, { 0x3019, 0x3018 },
      2200, 1125, 60, false, .max_fps = 60,
      .sig = { { 0x3009, 0x01 }, { 0x3007, 0x40 }, { 0x3000, 0 } } },
    /* JXF22 (81 MHz over 2400 pixels) and JXH42 (36 MHz over 1600) */
    { "jxf22", "ingenic-t20", 0x40, 1, { 0x21, 0x20 }, { 0x23, 0x22 },
      1200, 1350, 25, false, .via = true },
    { "jxh42", "ingenic-t20", 0x30, 1, { 0x21, 0x20 }, { 0x23, 0x22 },
      1600, 900, 25 },
    /* SC2232H: 78 MHz over 2080 (DVP), 54 MHz over 2400 (15 fps) */
    { "sc2232h", "ingenic-t21", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2080, 1500, 25, true, .no_x2 = true },
    { "sc2232h", "ingenic-t31", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2400, 1500, 15, true, .no_x2 = true },
    /* SC3335: 102 and 86.375 MHz (T31, T40), 72 (T40), 101.25 (T23) */
    { "sc3335", "ingenic-t31", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1250, 1632, 25, true,
      .sig = { { 0x36e9, 0x50 }, { 0x36ea, 0x1e }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c }, { 0x36ed, 0x24 } }, .no_x2 = true },
    { "sc3335", "ingenic-t31", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1250, 1382, 25, true,
      .sig = { { 0x36e9, 0x20 }, { 0x36ea, 0x2e }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c }, { 0x36ed, 0x14 } }, .no_x2 = true },
    { "sc3335", "ingenic-t40", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1250, 1632, 25, true,
      .sig = { { 0x36e9, 0x50 }, { 0x36ea, 0x1e }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c }, { 0x36ed, 0x24 } }, .no_x2 = true },
    { "sc3335", "ingenic-t40", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1250, 1440, 20, true,
      .sig = { { 0x36e9, 0x20 }, { 0x36ea, 0x34 }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c }, { 0x36ed, 0x24 } }, .no_x2 = true },
    { "sc3335", "ingenic-t23", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1250, 1620, 25, true,
      .sig = { { 0x36e9, 0x29 }, { 0x36ea, 0x71 }, { 0x36eb, 0x00 },
          { 0x36ec, 0x00 }, { 0x36ed, 0x24 } }, .no_x2 = true },
    /* SC3338 */
    { "sc3338", "ingenic-t31", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1250, 1632, 25, true,
      .sig = { { 0x36e9, 0x54 }, { 0x36ea, 0x11 }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c }, { 0x36ed, 0x26 } }, .no_x2 = true },
    { "sc3338", "ingenic-t31", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1250, 1320, 30, true,
      .sig = { { 0x36e9, 0x53 }, { 0x36ea, 0x0b }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c }, { 0x36ed, 0x26 } }, .no_x2 = true },
    { "sc3338", "ingenic-t31", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1250, 408, 100, true, .max_fps = 60,
      .sig = { { 0x36e9, 0x54 }, { 0x36ea, 0x11 }, { 0x36eb, 0x0d },
          { 0x36ec, 0x2c }, { 0x36ed, 0x26 } }, .no_x2 = true },
    { "sc3338", "ingenic-t40", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1250, 1632, 25, true,
      .sig = { { 0x36e9, 0x54 }, { 0x36ea, 0x11 }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c }, { 0x36ed, 0x26 } }, .no_x2 = true },
    { "sc3338", "ingenic-t41", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1250, 1350, 30, true,
      .sig = { { 0x36e9, 0x54 }, { 0x36ea, 0x00 }, { 0x36eb, 0x00 },
          { 0x36ec, 0x00 }, { 0x36ed, 0x00 } } },
    /* SC401AI: 126 MHz over 2800; the T41 ZRT driver 237.6 MHz over 3000 */
    { "sc401ai", "ingenic-t31", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2800, 1800, 25, true,
      .sig = { { 0x36e9, 0x23 }, { 0x36ea, 0x39 }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c }, { 0x36ed, 0x24 }, { 0x36f9, 0x23 },
          { 0x36fa, 0x39 }, { 0x36fb, 0x33 }, { 0x36fc, 0x10 } },
      .no_x2 = true },
    { "sc401ai", "ingenic-t40", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2800, 1800, 25, true,
      .sig = { { 0x36e9, 0x23 }, { 0x36ea, 0x39 }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c }, { 0x36ed, 0x24 }, { 0x36f9, 0x23 },
          { 0x36fa, 0x39 }, { 0x36fb, 0x33 }, { 0x36fc, 0x10 } },
      .no_x2 = true },
    { "sc401ai", "ingenic-t32", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2800, 1500, 30, true,
      .sig = { { 0x36e9, 0x23 }, { 0x36ea, 0x39 }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c }, { 0x36ed, 0x24 }, { 0x36f9, 0x23 },
          { 0x36fa, 0x39 }, { 0x36fb, 0x33 }, { 0x36fc, 0x10 } },
      .no_x2 = true },
    { "sc401ai", "ingenic-t41", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2800, 1500, 30, true,
      .sig = { { 0x36e9, 0x23 }, { 0x36ea, 0x39 }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c }, { 0x36ed, 0x24 }, { 0x36f9, 0x23 },
          { 0x36fa, 0x39 }, { 0x36fb, 0x33 }, { 0x36fc, 0x10 } },
      .no_x2 = true },
    { "sc401ai", "ingenic-t41", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2800, 2000, 15, true,
      .sig = { { 0x36e9, 0x43 }, { 0x36ea, 0x39 }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c }, { 0x36ed, 0x24 }, { 0x36f9, 0x44 },
          { 0x36fa, 0x39 }, { 0x36fb, 0x33 }, { 0x36fc, 0x10 } },
      .no_x2 = true },
    { "sc401ai", "ingenic-t41", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2800, 1500, 20, true,
      .sig = { { 0x36e9, 0x43 }, { 0x36ea, 0x39 }, { 0x36eb, 0x0d },
          { 0x36ec, 0x1c }, { 0x36ed, 0x24 }, { 0x36f9, 0x44 },
          { 0x36fa, 0x39 }, { 0x36fb, 0x33 }, { 0x36fc, 0x10 } },
      .no_x2 = true },
    { "sc401ai", "ingenic-t41", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1500, 2640, 30, true,
      .sig = { { 0x36e9, 0x53 }, { 0x36ea, 0x35 }, { 0x36eb, 0x0c },
          { 0x36ec, 0x0c }, { 0x36ed, 0x34 }, { 0x36f9, 0x53 },
          { 0x36fa, 0xf5 }, { 0x36fb, 0x04 }, { 0x36fc, 0x00 } } },
    { "sc401ai", "ingenic-t41", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      1500, 2640, 30, true,
      .sig = { { 0x36e9, 0x44 }, { 0x36ea, 0x35 }, { 0x36eb, 0x0c },
          { 0x36ec, 0x0c }, { 0x36ed, 0x34 }, { 0x36f9, 0x40 },
          { 0x36fa, 0x35 }, { 0x36fb, 0x04 }, { 0x36fc, 0x00 } } },
    /* SC4336P: 126 MHz over 2800, the T31 table writes neither length */
    { "sc4336p", "ingenic-t32", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2800, 1500, 30, true, .sig = { { 0x36e9, 0x53 } } },
    { "sc4336p", "ingenic-t32", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2837, 740, 60, true, .max_fps = 60, .sig = { { 0x36e9, 0x53 } } },
    { "sc4336p", "ingenic-t41", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2736, 1535, 30, true, .sig = { { 0x36e9, 0x53 } } },
    { "sc4336p", "ingenic-t31", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2800, 1500, 30, true, .sig = { { 0x36e9, 0x44 } }, .no_x2 = true },
    /* SC830AI */
    { "sc830ai", "ingenic-t41", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2100, 2250, 30, true,
      .sig = { { 0x36e9, 0x24 }, { 0x36ea, 0x0a }, { 0x36eb, 0x05 },
          { 0x36ec, 0x03 }, { 0x36ed, 0x22 } } },
    { "sc830ai", "ingenic-t41", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2025, 1500, 60, true, .max_fps = 60,
      .sig = { { 0x36e9, 0x00 }, { 0x36ea, 0x09 }, { 0x36eb, 0x05 },
          { 0x36ec, 0x03 }, { 0x36ed, 0x22 } } },
    { "sc830ai", "ingenic-t41", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2100, 1125, 60, true, .max_fps = 60,
      .sig = { { 0x36e9, 0x53 }, { 0x36ea, 0x07 }, { 0x36eb, 0x04 },
          { 0x36ec, 0x03 }, { 0x36ed, 0x22 } } },
    { "sc830ai", "ingenic-t40", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2100, 2284, 15, true,
      .sig = { { 0x36e9, 0x53 }, { 0x36ea, 0x08 }, { 0x36eb, 0x14 },
          { 0x36ec, 0x03 }, { 0x36ed, 0x22 } } },
    { "sc830ai", "ingenic-t40", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2100, 2284, 30, true,
      .sig = { { 0x36e9, 0x53 }, { 0x36ea, 0x08 }, { 0x36eb, 0x04 },
          { 0x36ec, 0x03 }, { 0x36ed, 0x22 } } },
    { "sc830ai", "ingenic-t40", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      4200, 2250, 20, true,
      .sig = { { 0x36e9, 0x53 }, { 0x36ea, 0x0c }, { 0x36eb, 0x04 },
          { 0x36ec, 0x03 }, { 0x36ed, 0x22 } } },
    { "sc830ai", "ingenic-t40", 0x30, 2, { 0x320c, 0x320d }, { 0x320e, 0x320f },
      2400, 2250, 15, true,
      .sig = { { 0x36e9, 0x53 }, { 0x36ea, 0x09 }, { 0x36eb, 0x04 },
          { 0x36ec, 0x03 }, { 0x36ed, 0x22 } } },
    /* MIS2008: 76 MHz over 2252 (T31), 72 MHz over 2133 and 2560 (T40) */
    { "mis2008", "ingenic-t31", 0x30, 2, { 0x3202, 0x3203 },
      { 0x3200, 0x3201 }, 2252, 1350, 25 },
    { "mis2008", "ingenic-t40", 0x30, 2, { 0x3202, 0x3203 },
      { 0x3200, 0x3201 }, 2133, 1125, 30 },
    { "mis2008", "ingenic-t40", 0x30, 2, { 0x3202, 0x3203 },
      { 0x3200, 0x3201 }, 2560, 1125, 25 },
    /* OS03A10: 71.91072 MHz over 1476; the stock T41 camera runs 25 fps */
    { "os03a10", "ingenic-t32", 0x36, 2, { 0x380c, 0x380d },
      { 0x380e, 0x380f }, 1476, 1624, 30, true,
      .sig = { { 0x0305, 0x48 }, { 0x0325, 0x90 } } },
    { "os03a10", "ingenic-t33", 0x36, 2, { 0x380c, 0x380d },
      { 0x380e, 0x380f }, 1476, 1624, 30, true,
      .sig = { { 0x0305, 0x48 }, { 0x0325, 0x90 } } },
    { "os03a10", "ingenic-t41", 0x36, 2, { 0x380c, 0x380d },
      { 0x380e, 0x380f }, 1476, 1624, 30, true,
      .sig = { { 0x0305, 0x48 }, { 0x0325, 0x90 } } },
    { "os03a10", "ingenic-t41", 0x36, 2, { 0x380c, 0x380d },
      { 0x380e, 0x380f }, 1476, 1948, 25.01, true,
      .sig = { { 0x0305, 0x48 }, { 0x0325, 0x90 } } },
    /* OS05A10: the sclk of each table over its line length */
    { "os05a10", "ingenic-t31", 0x36, 2, { 0x380c, 0x380d },
      { 0x380e, 0x380f }, 3696, 2337, 12.5, true, .no_x2 = true },
    { "os05a10", "ingenic-t31", 0x36, 2, { 0x380c, 0x380d },
      { 0x380e, 0x380f }, 2880, 2496, 15, true, .no_x2 = true },
    { "os05a10", "ingenic-t23", 0x36, 2, { 0x380c, 0x380d },
      { 0x380e, 0x380f }, 2032, 2112, 25, true, .no_x2 = true },
    { "os05a10", "ingenic-t40", 0x36, 2, { 0x380c, 0x380d },
      { 0x380e, 0x380f }, 1648, 2112, 30, true, .no_x2 = true },
    { "os05a10", "ingenic-t20", 0x36, 2, { 0x380c, 0x380d },
      { 0x380e, 0x380f }, 2880, 2496, 15.02, true, .no_x2 = true },
    /* OV9732: 36 MHz over 1478; the T23 table writes the low byte only */
    { "ov9732", "ingenic-t23", 0x36, 2, { 0x380c, 0x380d },
      { 0x380e, 0x380f }, 1478, 974, 25, true, .no_x2 = true,
      .lo_only = true },
    { "ov9732", "ingenic-t31", 0x36, 2, { 0x380c, 0x380d },
      { 0x380e, 0x380f }, 1478, 974, 25, true, .no_x2 = true,
      .lo_only = true },
    { "ov9732", "ingenic-t40", 0x36, 2, { 0x380c, 0x380d },
      { 0x380e, 0x380f }, 1478, 974, 25, true, .no_x2 = true },
};

/* The registers the row's table writes, a line length @hts_mul times it */
static unsigned row_writes(const Row *r, unsigned hts_mul, Write *w)
{
    unsigned n = 0;

    for (unsigned i = 0; r->sig[i].reg; i++) {
        w[n++] = r->sig[i];
    }
    w[n++] = (Write){ r->hts_reg[0], r->hts * hts_mul >> 8 };
    w[n++] = (Write){ r->hts_reg[1], r->hts * hts_mul & 0xff };
    if (r->via) {
        w[n++] = (Write){ 0xc0, r->vts_reg[1] };
        w[n++] = (Write){ 0xc1, r->vts & 0xff };
        w[n++] = (Write){ 0xc2, r->vts_reg[0] };
        w[n++] = (Write){ 0xc3, r->vts >> 8 };
    } else {
        if (!r->lo_only) {
            w[n++] = (Write){ r->vts_reg[0], r->vts >> 8 };
        }
        w[n++] = (Write){ r->vts_reg[1], r->vts & 0xff };
    }
    if (r->stream_on) {
        w[n++] = (Write){ 0x0100, 1 };
    }
    return n;
}

/* An "fps" given (0: none) is the most the rate may be, the registers' else */
static void check_row(const Row *r, unsigned hts_mul, unsigned fps)
{
    Write w[24];
    unsigned n = row_writes(r, hts_mul, w);
    double rate = r->fps / hts_mul;
    double want = MIN(rate, fps ?: r->max_fps ?: 30) * SECONDS;
    uint64_t got = frames_fps(r->machine, r->model, r->addr, r->reg_bytes, w,
                              n, fps);

    g_test_message("%s on %s hts %u vts %u fps %u: %" PRIu64 " frames, want "
                   "%.1f", r->model, r->machine, r->hts * hts_mul, r->vts,
                   fps, got, want);
    g_assert_cmpfloat(fabs(got - want), <=, 1.5 + want / 100);
}

static void test_rows(void)
{
    for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
        if (qtest_has_machine(rows[i].machine)) {
            /* the driver's table, then a line twice as long: half the rate */
            check_row(&rows[i], 1, 0);
            if (!rows[i].no_x2) {
                check_row(&rows[i], 2, 0);
            }
            /* the property is a limit: above it the rate stops, below not */
            if (rows[i].fps > 30) {
                check_row(&rows[i], 1, 30);
                check_row(&rows[i], 1, 100);
            } else if (i % 8 == 0) {
                check_row(&rows[i], 1, 10);
                check_row(&rows[i], 1, 60);
            }
        }
    }
}

/* The guest's frames follow the registers up, down and up again */
static void test_follow(void)
{
    const Row *r = &rows[0];
    Write w[24];
    unsigned n;
    QTestState *qts;

    for (r = rows; strcmp(r->model, "gc4653") || r->fps != 60; r++) {
        g_assert(r < rows + ARRAY_SIZE(rows));
    }
    n = row_writes(r, 1, w);
    qts = sensor_up(r->machine, r->model, r->addr, r->reg_bytes, w, n, 0);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpfloat(fabs((double)frames_in(qts, 2) - 120), <=, 3);
    /* set_fps: twice the frame length is half the rate, and back */
    write_reg(qts, 2, 0x340, r->vts * 2 >> 8);
    write_reg(qts, 2, 0x341, r->vts * 2 & 0xff);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpfloat(fabs((double)frames_in(qts, 2) - 60), <=, 3);
    write_reg(qts, 2, 0x340, r->vts >> 8);
    write_reg(qts, 2, 0x341, r->vts & 0xff);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpfloat(fabs((double)frames_in(qts, 2) - 120), <=, 3);
    qtest_quit(qts);
}

/* A model with no line time: the property is its rate, 30 where not given */
static void test_no_line_time(void)
{
    static const struct { unsigned fps, want; } t[] = {
        { 0, 30 }, { 20, 20 }, { 60, 60 },
    };

    for (unsigned i = 0; i < ARRAY_SIZE(t); i++) {
        uint64_t got = frames_fps("ingenic-t31", "gc2063", 0x37, 1, NULL, 0,
                                  t[i].fps);

        g_test_message("gc2063 fps %u: %" PRIu64 " frames", t[i].fps, got);
        g_assert_cmpfloat(fabs((double)got - t[i].want * SECONDS), <=, 1.5);
    }
}

/* The frame rate the registers give stops at the row's, 60 a second here */
static void test_bound(void)
{
    const Write w[] = {
        { 0x324, 0xd0 }, { 0x326, 0x87 }, { 0x335, 0x51 }, { 0x336, 0x87 },
        { 0x342, 0x04 }, { 0x343, 0xe2 }, { 0x340, 0x00 }, { 0x341, 0x20 },
    };
    uint64_t got = frames_of("ingenic-t31", "gc4653", 0x29, 2, w,
                             ARRAY_SIZE(w));

    /* 72000 lines a second over 32 lines would be 2250 a second */
    g_test_message("gc4653 vts 32: %" PRIu64 " frames", got);
    g_assert_cmpfloat(fabs((double)got - 60 * SECONDS), <=, 3);
}

static uint8_t read_reg(QTestState *qts, uint16_t reg)
{
    qtest_writel(qts, I2C0 + 0x10, reg >> 8);
    qtest_writel(qts, I2C0 + 0x10, reg & 0xff);
    qtest_writel(qts, I2C0 + 0x10, 0x300);
    return qtest_readl(qts, I2C0 + 0x10) & 0xff;
}

/*
 * The SC4336P's T31 table writes no line length: the driver reads the
 * part's own and takes the frame length for a rate from it
 */
static void test_sc4336p_own_length(void)
{
    const Write sig = { 0x36e9, 0x44 };
    QTestState *qts = sensor_up("ingenic-t31", "sc4336p", 0x30, 2, &sig, 1, 0);
    unsigned hts = read_reg(qts, 0x320c) << 8 | read_reg(qts, 0x320d);
    unsigned vts;

    g_assert_cmpuint(hts, ==, 2800);
    vts = 126000000 / (hts * 15);
    write_reg(qts, 2, 0x320e, vts >> 8);
    write_reg(qts, 2, 0x320f, vts & 0xff);
    write_reg(qts, 2, 0x0100, 1);
    qtest_clock_step(qts, 100000000);
    g_assert_cmpfloat(fabs((double)frames_in(qts, 2) - 30), <=, 1.5);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    if (qtest_has_machine("ingenic-t41")) {
        qtest_add_func("sensor-line/gc4023-t41", test_t41);
        qtest_add_func("sensor-line/gc4023-other-parts", test_other_parts);
    }
    if (qtest_has_machine("ingenic-t33")) {
        qtest_add_func("sensor-line/cv2005", test_cv2005);
    }
    qtest_add_func("sensor-line/driver-tables", test_rows);
    qtest_add_func("sensor-line/follows-registers", test_follow);
    qtest_add_func("sensor-line/no-line-time", test_no_line_time);
    qtest_add_func("sensor-line/bound", test_bound);
    qtest_add_func("sensor-line/sc4336p-own-length", test_sc4336p_own_length);
    return g_test_run();
}
