/*
 * QTest testcase for a guest's CPU beside ISP frames that take the host
 * longer than the sensor sends them
 *
 * - T41: such frames go on releasing the BQL for their passes, one after
 *   the other, and do not turn to holding it, which starved a guest that
 *   had work to do;
 * - T41: the idle request (0x200 bit 0) of a CPU that then takes the
 *   statistics' buffers back, as tx-isp does at each stop, is not answered
 *   at 0x204 while a frame that has yet to write them is in a pass;
 * - T31: nor does a frame write them once the CPU has ended its data while
 *   it was in a pass: the CSI receiver put in reset, the ISP's clock gated,
 *   the VIC stopped or the sensor put in standby;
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
#define PROG_EXC        (PROG_LOAD + 0x08)
#define MB_PA           0x00400000
#define MB_CAUSE        0x00            /* an exception's, bit 0 set */
#define MB_DONE         0x08            /* the rounds made */
#define MB_EPC          0x0c
#define MB_SETTING      0x10            /* written and read back, or 0 */
#define MB_GO           0x14
#define MB_OTHER        0x18            /* a register of another device */
#define MB_STATUS       0x1c            /* one of the ISP's */
#define MB_MISS         0x20            /* what read back wrong */
#define MB_WAITS        0x24            /* reads of the idle word */
#define MB_DELAY        0x28            /* reads before the stop */
#define MB_POLL         0x2c
#define MB_LIST         0x40            /* of addresses and values */

#define CPM_CLKGR0      0x10000020
#define GPIO            0x10010000
#define ISP             0x13300000

/* What each program begins with */
static const uint32_t head[] = {
    0x10000009,         /* 00: b 28 */
    0x00000000,         /* 04: nop */
    /* an exception */
    0x3c1aa040,         /* 08: lui k0, 0xa040 */
    0x401b7000,         /* 0c: mfc0 k1, c0_epc */
    0xaf5b000c,         /* 10: sw k1, 12(k0) */
    0x401b6800,         /* 14: mfc0 k1, c0_cause */
    0x377b0001,         /* 18: ori k1, k1, 1 */
    0xaf5b0000,         /* 1c: sw k1, 0(k0) */
    0x1000ffff,         /* 20: b 20 */
    0x00000000,         /* 24: nop */
};

/* Accesses to the ISP and another device, over and over */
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
};

/*
 * Each time MB_GO changes: MB_DELAY reads of another device, the writes of
 * the list at MB_LIST, a wait for bit 0 of the word at MB_POLL, if any, the
 * reads that it took left in MB_WAITS, and the four buffers' first words
 * poisoned
 */
static const uint32_t stop_program[] = {
    0x3c10a040,         /* 00: lui s0, 0xa040 */
    0x40806000,         /* 04: mtc0 zero, c0_status */
    0x3c13a100,         /* 08: lui s3, 0xa100 */
    0x3c14a5c3,         /* 0c: lui s4, 0xa5c3 */
    0x3c15b001,         /* 10: lui s5, 0xb001 */
    0x00009025,         /* 14: or s2, zero, zero */
    0x8e080014,         /* 18: lw t0, 20(s0) */
    0x1112fffe,         /* 1c: beq t0, s2, 18 */
    0x26110040,         /* 20: addiu s1, s0, 64 */
    0x01009025,         /* 24: or s2, t0, zero */
    0x8e0b0028,         /* 28: lw t3, 40(s0) */
    0x8ea00000,         /* 2c: lw zero, 0(s5) */
    0x1560fffe,         /* 30: bnez t3, 2c */
    0x256bffff,         /* 34: addiu t3, t3, -1 */
    0x8e290000,         /* 38: lw t1, 0(s1) */
    0x8e2a0004,         /* 3c: lw t2, 4(s1) */
    0x11200003,         /* 40: beqz t1, 50 */
    0x26310008,         /* 44: addiu s1, s1, 8 */
    0x1000fffb,         /* 48: b 38 */
    0xad2a0000,         /* 4c: sw t2, 0(t1) */
    0x8e0c002c,         /* 50: lw t4, 44(s0) */
    0x11800005,         /* 54: beqz t4, 6c */
    0x00004825,         /* 58: or t1, zero, zero */
    0x8d880000,         /* 5c: lw t0, 0(t4) */
    0x31080001,         /* 60: andi t0, t0, 1 */
    0x1100fffd,         /* 64: beqz t0, 5c */
    0x25290001,         /* 68: addiu t1, t1, 1 */
    0xae740000,         /* 6c: sw s4, 0(s3) */
    0xae741000,         /* 70: sw s4, 0x1000(s3) */
    0xae742000,         /* 74: sw s4, 0x2000(s3) */
    0xae743000,         /* 78: sw s4, 0x3000(s3) */
    0xae090024,         /* 7c: sw t1, 36(s0) */
    0xae120008,         /* 80: sw s2, 8(s0) */
    0x1000ffe4,         /* 84: b 18 */
    0x00000000,         /* 88: nop */
};
#define STOP_BUFS       0x01000000
#define STOP_STEP       0x1000
#define STOP_POISON     0xa5c30000

/* The general exception vector: to PROG_EXC */
static const uint32_t vector[] = {
    0x3c1a8001,         /* lui k0, 0x8001 */
    0x375a0008,         /* ori k0, k0, 8 */
    0x03400008,         /* jr k0 */
    0x00000000,         /* nop */
};

static QTestState *boot(const uint32_t *prog, unsigned words, const char *args)
{
    unsigned len = sizeof(head) + words * 4;
    g_autofree uint8_t *img = g_malloc0(64 + len);
    g_autofree char *path = NULL;
    int fd = g_file_open_tmp("ingenic-isp-late-XXXXXX", &path, NULL);
    QTestState *qts;

    stl_be_p(img, 0x27051956);
    stl_be_p(img + 12, len);
    stl_be_p(img + 16, PROG_LOAD);
    stl_be_p(img + 20, PROG_LOAD);
    img[28] = 5;                        /* Linux */
    img[29] = 5;                        /* MIPS */
    img[30] = 2;                        /* kernel */
    for (unsigned i = 0; i < ARRAY_SIZE(head); i++) {
        stl_le_p(img + 64 + 4 * i, head[i]);
    }
    for (unsigned i = 0; i < words; i++) {
        stl_le_p(img + 64 + sizeof(head) + 4 * i, prog[i]);
    }
    g_assert(write(fd, img, 64 + len) == 64 + len);
    close(fd);
    qts = qtest_initf("-accel tcg -kernel %s %s", path, args);
    unlink(path);

    for (unsigned i = 0; i < ARRAY_SIZE(vector); i++) {
        qtest_writel(qts, 0x180 + 4 * i, vector[i]);
    }
    qtest_writel(qts, CPM_CLKGR0, 0);
    return qts;
}

static QTestState *start(const char *args, uint32_t setting, uint32_t status)
{
    QTestState *qts = boot(program, ARRAY_SIZE(program), args);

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

typedef struct Write {
    uint32_t addr, val;
} Write;

#define I2C0            0x10050000
#define T31_CSI         0x10023000

/* How a guest ends a stream, and what has it begin again */
typedef struct Stop {
    const char *name;
    bool t41;
    Write stop[8], undo[8];
    uint32_t poll;
} Stop;

static const Stop stops[] = {
    { "t41-idle", true, { { ISP + 0x200, 1 } },
      { { ISP + 0x24, 1u << 2 }, { ISP + 0x1000, 1 } }, ISP + 0x204 },
    { "t31-csi", false, { { T31_CSI + 0x0c, 0 }, { T31_CSI + 0x10, 0 } },
      { { T31_CSI + 0x0c, 1 }, { T31_CSI + 0x10, 1 } } },
    { "t31-gate", false, { { CPM_CLKGR0, 1u << 23 } }, { { CPM_CLKGR0, 0 } } },
    { "t31-vic", false, { { ISP + 0xe0000, 4 } }, { { ISP + 0xe0000, 1 } } },
    /* an imx307's register 0x3000 through the I2C controller */
    { "t31-standby", false,
      { { I2C0 + 0x6c, 0 }, { I2C0 + 0x04, 0x1a }, { I2C0 + 0x6c, 1 },
        { I2C0 + 0x10, 0x30 }, { I2C0 + 0x10, 0x00 }, { I2C0 + 0x10, 0x201 } },
      { { I2C0 + 0x10, 0x30 }, { I2C0 + 0x10, 0x00 },
        { I2C0 + 0x10, 0x200 } } },
};

/* The stop program's round @n, @delay reads before it */
static void run_program(QTestState *qts, unsigned n, uint32_t delay)
{
    unsigned t;

    qtest_writel(qts, MB_PA + MB_DELAY, delay);
    qtest_writel(qts, MB_PA + MB_GO, n);
    for (t = 0; t < 10000 && qtest_readl(qts, MB_PA + MB_DONE) != n; t++) {
        g_usleep(1000);
    }
    check(qts);
    g_assert_cmpuint(t, <, 10000);
}

/*
 * Frames with the defog's statistics, their passes 30 ms of the 33 or more
 * from one to the next. A frame's block begins with its number, so that a
 * poisoned word tells whether it was written. Rounds go on until an idle
 * request has come with a frame in a pass, which the host's speed decides
 */
static void test_stop(const void *opaque)
{
    const Stop *st = opaque;
    QTestState *qts = boot(stop_program, ARRAY_SIZE(stop_program), st->t41 ?
                           "-machine ingenic-t41 -m 128 "
                           "-device image-sensor,model=gc4023,bus=i2c0 "
                           "-global ingenic-isp.x-pass-delay-ms=30" :
                           "-machine ingenic-t31 -m 128 -device "
                           "image-sensor,model=imx307,bus=i2c0,mclk-gate=off "
                           "-global ingenic-isp.x-pass-delay-ms=30");
    uint32_t bufs = ISP + (st->t41 ? 0xc28c : 0x5b80);
    uint32_t done = bufs + (st->t41 ? 0x28 : 0x24);
    unsigned waited = 0, per_ms;
    int64_t began;

    if (st->t41) {
        qtest_writel(qts, ISP + 0x40, 1u << 20);
        qtest_writel(qts, ISP + 0x1000, 1);
        qtest_writel(qts, ISP + 0x80, 1280 << 16 | 720);
        qtest_writel(qts, ISP + 0xc008, 72 << 16 | 70);
    } else {
        qtest_writel(qts, ISP + 0x4, 1280 << 16 | 720);
        for (int i = 0; i <= 10; i += 2) {
            qtest_writel(qts, ISP + 0x5800 + i * 2,
                         i * 72 | (i < 10 ? (i + 1) * 72 << 16 : 0));
        }
        for (int i = 0; i <= 18; i += 2) {
            qtest_writel(qts, ISP + 0x5820 + i * 2,
                         i * 70 | (i < 18 ? (i + 1) * 70 << 16 : 0));
        }
        for (int off = 0x08; off <= 0x10; off += 4) {
            qtest_writel(qts, T31_CSI + off, 1);
        }
        qtest_writel(qts, ISP + 0xe000c, 2);        /* from the CSI */
    }
    for (unsigned i = 0; i < 4; i++) {
        qtest_writel(qts, bufs + 4 + i * 4, STOP_BUFS + i * STOP_STEP);
    }
    qtest_writel(qts, bufs, 3);
    qtest_writel(qts, ISP + (st->t41 ? 0x80000 : 0xe0000), 1);
    /* with nothing to write yet: how fast the CPU reads on this host */
    began = g_get_monotonic_time();
    run_program(qts, 1, 1000000);
    per_ms = 1000000 * 1000LL / (g_get_monotonic_time() - began);
    for (unsigned i = 0; st->stop[i].addr; i++) {
        qtest_writel(qts, MB_PA + MB_LIST + i * 8,
                     st->stop[i].addr | 0xa0000000);
        qtest_writel(qts, MB_PA + MB_LIST + i * 8 + 4, st->stop[i].val);
    }
    qtest_writel(qts, MB_PA + MB_POLL, st->poll ? st->poll | 0xa0000000 : 0);
    for (unsigned n = 1; n <= 12 || (st->poll && !waited && n < 60); n++) {
        uint32_t last = qtest_readl(qts, done);
        unsigned t;

        for (t = 0; t < 1000 && qtest_readl(qts, done) == last; t++) {
            g_usleep(10 * 1000);
        }
        g_assert_cmpuint(t, <, 1000);
        /*
         * A write from here lands between two frames: the CPU stops them
         * 0 to 36 ms later, in most rounds in the next frame's passes
         */
        run_program(qts, n + 1, per_ms * 3 * (n % 13));
        waited += qtest_readl(qts, MB_PA + MB_WAITS) > 1;
        g_usleep(200 * 1000);
        for (unsigned i = 0; i < 4; i++) {
            g_assert_cmphex(qtest_readl(qts, STOP_BUFS + i * STOP_STEP), ==,
                            STOP_POISON);
        }
        for (unsigned i = 0; st->undo[i].addr; i++) {
            qtest_writel(qts, st->undo[i].addr, st->undo[i].val);
        }
    }
    g_assert_true(!st->poll || waited);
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
    for (int i = 0; i < ARRAY_SIZE(stops); i++) {
        g_autofree char *path = g_strdup_printf("ingenic-isp-late/%s",
                                                stops[i].name);

        qtest_add_data_func(path, &stops[i], test_stop);
    }
    qtest_add_func("ingenic-isp-late/t20", test_t20);
    return g_test_run();
}
