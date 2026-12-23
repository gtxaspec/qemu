/*
 * QTest testcase for a guest's CPU beside ISP frames that take the host
 * longer than the sensor sends them
 *
 * - T41: such frames go on releasing the BQL for their passes, one after
 *   the other, and do not turn to holding it, which starved a guest that
 *   had work to do;
 * - T20: a frame's work is done without the BQL. The CPU writes a word of
 *   the core that a frame does not write, which reads back at once whether
 *   the frame holds it or not, reads another device and reads the
 *   interrupt status, which waits for the frame, over and over, while the
 *   frames come out whole.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#define PROG_LOAD       0x80010000
#define PROG_EXC        (PROG_LOAD + 0x54)
#define MB_PA           0x00400000
#define MB_CAUSE        0x00            /* an exception's, bit 0 set */
#define MB_DONE         0x08            /* the rounds made */
#define MB_EPC          0x0c
#define MB_SETTING      0x10            /* written and read back, or 0 */
#define MB_GO           0x14
#define MB_OTHER        0x18            /* a register of another device */
#define MB_STATUS       0x1c            /* one of the ISP's */
#define MB_MISS         0x20            /* what read back wrong */

#define CPM_CLKGR0      0x10000020
#define GPIO            0x10010000
#define ISP             0x13300000

static const uint32_t program[] = {
    0x3c10a040,         /* 00: lui s0, 0xa040 */
    0x40806000,         /* 04: mtc0 zero, c0_status */
    0x8e080014,         /* 08: lw t0, 20(s0) */
    0x1100fffe,         /* 0c: beqz t0, 8 */
    0x8e110010,         /* 10: lw s1, 16(s0) */
    0x8e130018,         /* 14: lw s3, 24(s0) */
    0x00009025,         /* 18: or s2, zero, zero */
    0x8e14001c,         /* 1c: lw s4, 28(s0) */
    0x26520001,         /* 20: addiu s2, s2, 1 */
    0x12200006,         /* 24: beqz s1, 40 */
    0x00000000,         /* 28: nop */
    0xae320000,         /* 2c: sw s2, 0(s1) */
    0x8e280000,         /* 30: lw t0, 0(s1) */
    0x11120002,         /* 34: beq t0, s2, 40 */
    0x00000000,         /* 38: nop */
    0xae080020,         /* 3c: sw t0, 32(s0) */
    0x8e600000,         /* 40: lw zero, 0(s3) */
    0x8e800000,         /* 44: lw zero, 0(s4) */
    0xae120008,         /* 48: sw s2, 8(s0) */
    0x1000fff3,         /* 4c: b 1c */
    0x00000000,         /* 50: nop */
    /* an exception */
    0x3c1aa040,         /* 54: lui k0, 0xa040 */
    0x401b7000,         /* 58: mfc0 k1, c0_epc */
    0xaf5b000c,         /* 5c: sw k1, 12(k0) */
    0x401b6800,         /* 60: mfc0 k1, c0_cause */
    0x377b0001,         /* 64: ori k1, k1, 1 */
    0xaf5b0000,         /* 68: sw k1, 0(k0) */
    0x1000ffff,         /* 6c: b 6c */
    0x00000000,         /* 70: nop */
};

/* The general exception vector: to PROG_EXC */
static const uint32_t vector[] = {
    0x3c1a8001,         /* lui k0, 0x8001 */
    0x375a0054,         /* ori k0, k0, 0x54 */
    0x03400008,         /* jr k0 */
    0x00000000,         /* nop */
};

static QTestState *start(const char *args, uint32_t setting, uint32_t status)
{
    uint8_t img[64 + sizeof(program)] = { 0 };
    g_autofree char *path = NULL;
    int fd = g_file_open_tmp("ingenic-isp-late-XXXXXX", &path, NULL);
    QTestState *qts;

    stl_be_p(img, 0x27051956);
    stl_be_p(img + 12, sizeof(program));
    stl_be_p(img + 16, PROG_LOAD);
    stl_be_p(img + 20, PROG_LOAD);
    img[28] = 5;                        /* Linux */
    img[29] = 5;                        /* MIPS */
    img[30] = 2;                        /* kernel */
    for (unsigned i = 0; i < ARRAY_SIZE(program); i++) {
        stl_le_p(img + 64 + 4 * i, program[i]);
    }
    g_assert(write(fd, img, sizeof(img)) == sizeof(img));
    close(fd);
    qts = qtest_initf("-accel tcg -kernel %s %s", path, args);
    unlink(path);

    for (unsigned i = 0; i < ARRAY_SIZE(vector); i++) {
        qtest_writel(qts, 0x180 + 4 * i, vector[i]);
    }
    qtest_writel(qts, CPM_CLKGR0, 0);
    qtest_writel(qts, MB_PA + MB_SETTING, setting ? setting | 0xa0000000 : 0);
    qtest_writel(qts, MB_PA + MB_OTHER, GPIO | 0xa0000000);
    qtest_writel(qts, MB_PA + MB_STATUS, status | 0xa0000000);
    qtest_writel(qts, MB_PA + MB_GO, 1);
    return qts;
}

static void check(QTestState *qts)
{
    uint32_t cause = qtest_readl(qts, MB_PA + MB_CAUSE);

    if (cause) {
        g_test_message("exception %u at 0x%08x", (cause >> 2) & 31,
                       qtest_readl(qts, MB_PA + MB_EPC));
    }
    g_assert_cmphex(cause, ==, 0);
    g_assert_cmphex(qtest_readl(qts, MB_PA + MB_MISS), ==, 0);
}

/* What the CPU reads last in a round, from the next round on */
static void read_last(QTestState *qts, uint32_t reg)
{
    uint32_t done = qtest_readl(qts, MB_PA + MB_DONE);

    qtest_writel(qts, MB_PA + MB_STATUS, reg | 0xa0000000);
    for (int t = 0; t < 1000; t++) {
        if (qtest_readl(qts, MB_PA + MB_DONE) > done + 1) {
            return;
        }
        g_usleep(10 * 1000);
    }
    g_assert_not_reached();
}

static unsigned passes(QTestState *qts)
{
    QDict *r = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': {"
                         "'path': '/machine/soc/isp', "
                         "'property': 'x-poke-passes'}}");
    unsigned n = qdict_get_int(r, "return");

    qobject_unref(r);
    return n;
}

/* 1080p, each pass 40 ms: every frame takes longer than the 40 ms of one */
static void test_t41(void)
{
    QTestState *qts = start("-machine ingenic-t41 -m 128 "
                            "-device image-sensor,model=gc4023,bus=i2c0 "
                            "-global ingenic-isp.x-poke=0x1000=1 "
                            "-global ingenic-isp.x-pass-delay-ms=40",
                            0, ISP + 0x80000);
    int64_t last = g_get_monotonic_time();
    unsigned n = 0, now;

    qtest_writel(qts, ISP + 0x40, 1u << 20);
    qtest_writel(qts, ISP + 0x1000, 1);
    qtest_writel(qts, ISP + 0xf0008, 1);
    qtest_writel(qts, ISP + 0x80080, 1920 << 16 | 1080);
    qtest_writel(qts, ISP + 0xf0100, 1920 << 16 | 1080);
    qtest_writel(qts, ISP + 0xf0180, 1920);
    qtest_writel(qts, ISP + 0xf0198, 1920);
    qtest_writel(qts, ISP + 0x80000, 1);
    /* 256 frames that hold the BQL would leave a gap of 10 s */
    while (n < 120) {
        g_usleep(20 * 1000);
        now = passes(qts);
        if (now != n) {
            last = g_get_monotonic_time();
            n = now;
        }
        g_assert_cmpint(g_get_monotonic_time() - last, <, 5 * G_USEC_PER_SEC);
    }
    check(qts);
    g_assert_cmpuint(qtest_readl(qts, MB_PA + MB_DONE), >, n);
    qtest_quit(qts);
}

#define T20_CORE        (ISP + 0x80000)
#define T20_W           64
#define T20_H           32
#define T20_BANK        0x02000000

/*
 * The core's test pattern, flat: every sample @v. An access is refused while
 * the CPU has one to the ISP waiting, which only a test does beside it:
 * written until all of it reads back
 */
static void t20_level(QTestState *qts, uint32_t v)
{
    unsigned set = 0;

    for (int t = 0; set < 3 && t < 1000; t++) {
        read_last(qts, GPIO);
        for (int i = 0; i < 3; i++) {
            qtest_writel(qts, T20_CORE + 0x9c8 + i * 4, v << 4);
        }
        set = 0;
        for (int i = 0; i < 3; i++) {
            set += qtest_readl(qts, T20_CORE + 0x9c8 + i * 4) == v << 4;
        }
    }
    g_assert_cmpuint(set, ==, 3);
    read_last(qts, ISP + 0x2000c);
}

/* The frame Temper kept, once it is that of @v throughout */
static void t20_wait_level(QTestState *qts, uint32_t v)
{
    for (int t = 0; t < 1000; t++) {
        uint32_t last = qtest_readl(qts, T20_BANK + T20_W * T20_H * 4 - 4);

        if (extract32(last, 16, 12) == v) {
            for (unsigned i = 0; i < T20_W * T20_H; i++) {
                uint32_t w = qtest_readl(qts, T20_BANK + 4 * i);

                g_assert_cmpuint(extract32(w, 16, 12), ==, v);
            }
            return;
        }
        g_usleep(10 * 1000);
    }
    g_assert_not_reached();
}

static void test_t20(void)
{
    QTestState *qts = start("-machine ingenic-t20 -m 128 "
                            "-device image-sensor,model=jxf22,bus=i2c0 "
                            "-global ingenic-t20-isp.x-pass-delay-ms=20",
                            T20_CORE + 0x2048, ISP + 0x2000c);
    uint32_t done;

    qtest_writel(qts, T20_CORE + 0x10, T20_W);
    qtest_writel(qts, T20_CORE + 0x14, T20_H);
    qtest_writel(qts, T20_CORE + 0x40, 0x137cf3fe);
    qtest_writel(qts, T20_CORE + 0x9c0, 1);
    qtest_writel(qts, T20_CORE + 0x9c4, 0);
    qtest_writel(qts, T20_CORE + 0x2c0, 0x83);
    qtest_writel(qts, T20_CORE + 0x2c4, 100);
    qtest_writel(qts, T20_CORE + 0x2cc, 2);
    qtest_writel(qts, T20_CORE + 0xa18, T20_BANK);
    qtest_writel(qts, T20_CORE + 0xa1c, T20_BANK);
    qtest_writel(qts, T20_CORE + 0xa24, T20_W * 4);
    qtest_writel(qts, T20_CORE + 0xa28, 1);
    t20_level(qts, 1024);
    read_last(qts, GPIO);
    qtest_writel(qts, ISP, 1);
    for (unsigned i = 0; i < 20; i++) {
        t20_wait_level(qts, 1024);
        done = qtest_readl(qts, MB_PA + MB_DONE);
        t20_level(qts, 2048);
        t20_wait_level(qts, 2048);
        t20_level(qts, 1024);
        check(qts);
        g_assert_cmpuint(qtest_readl(qts, MB_PA + MB_DONE), >, done);
    }
    /* stopped and started, a frame due or not */
    read_last(qts, GPIO);
    for (unsigned i = 0; i < 20; i++) {
        qtest_writel(qts, ISP, 4);
        g_usleep(3 * 1000 * i);
        qtest_writel(qts, ISP, 1);
        g_usleep(7 * 1000 * i);
    }
    t20_level(qts, 512);
    t20_wait_level(qts, 512);
    qtest_system_reset(qts);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("ingenic-isp-late/t41", test_t41);
    qtest_add_func("ingenic-isp-late/t20", test_t20);
    return g_test_run();
}
