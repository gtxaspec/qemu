/*
 * QTest testcase for the Ingenic T40/T41's UART under running cores
 *
 * The vendor 4.4 ingenic_uart driver keeps UIER in a shadow and takes no
 * lock in its interrupt handler. CPU0 runs the handler's stop_tx and CPU1,
 * which waits to see the shadow change, a writer's start_tx:
 *
 *     CPU0: shadow = 0x15; UIER = 0x15
 *     CPU1:                              shadow = 0x17; UIER = 0x17
 *
 * CPU1's write starts after CPU0's two adjacent stores, so UIER must end
 * at 0x17: at 0x15 the driver's console transmits no more. A T41NQ ends at
 * the older value in 2 of 1.2 million rounds (from userspace, interrupts
 * on). The host can always delay a vCPU thread between the stores, and how
 * often it does is the host's: from a few rounds to a third of them, with
 * the same binary. So order/ prints its count and has no limit. What must
 * not happen is TCG leaving the block to redo the UIER store, which delays
 * it by microseconds each time: no-recompile/ fails on that.
 *
 * The vendor consoles wait for ULSR's TDRQ and TEMT before each byte. In
 * tx-time/ CPU0 sends bursts and polls the same way: once the OST says a
 * burst's time on the line is over, the ULSR read after it must have both,
 * however late the host runs the model's timer.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"

#define PROG_LOAD       0x80010000
#define MB_PA           0x00400000
#define MB_ROUNDS       0x10
#define MB_BAD          0x14
#define MB_DONE         0x18
#define MB_START        0x1c

#define ROUNDS          20000
#define LOGGED_ROUNDS   100

/* where each core stores to UIER right after the shadow */
#define CPU0_IER        (PROG_LOAD + 0x5c)
#define CPU1_IER        (PROG_LOAD + 0xd4)

static const uint32_t program[] = {
    /* CPU0 */
    0x3c108040,         /* 00: lui s0, 0x8040 */
    0x3c11b003,         /* 04: lui s1, 0xb003 */
    0x00009025,         /* 08: or s2, zero, zero */
    0x8e08001c,         /* 0c: lw t0, 28(s0) */
    0x1100fffe,         /* 10: beq t0, zero, c */
    0x8e140010,         /* 14: lw s4, 16(s0) */
    0x3c088001,         /* 18: lui t0, 0x8001 */
    0x3508009c,         /* 1c: ori t0, t0, 0x9c */
    0x3c09b220,         /* 20: lui t1, 0xb220 */
    0xad280f00,         /* 24: sw t0, 3840(t1) */
    0xad200040,         /* 28: sw zero, 64(t1) */
    0x24080017,         /* 2c: addiu t0, zero, 23 */
    0xa2080000,         /* 30: sb t0, 0(s0) */
    0xae281004,         /* 34: sw t0, 4100(s1) */
    0x8e201004,         /* 38: lw zero, 4100(s1) */
    0x26520001,         /* 3c: addiu s2, s2, 1 */
    0xae120004,         /* 40: sw s2, 4(s0) */
    0x8e080008,         /* 44: lw t0, 8(s0) */
    0x1512fffe,         /* 48: bne t0, s2, 44 */
    0x00000000,         /* 4c: nop */
    0x92080000,         /* 50: lbu t0, 0(s0) */
    0x310800fd,         /* 54: andi t0, t0, 0xfd */
    0xa2080000,         /* 58: sb t0, 0(s0) */
    0xae281004,         /* 5c: sw t0, 4100(s1) */
    0x8e08000c,         /* 60: lw t0, 12(s0) */
    0x1512fffe,         /* 64: bne t0, s2, 60 */
    0x00000000,         /* 68: nop */
    0x8e281004,         /* 6c: lw t0, 4100(s1) */
    0x92090000,         /* 70: lbu t1, 0(s0) */
    0x11090004,         /* 74: beq t0, t1, 88 */
    0x00000000,         /* 78: nop */
    0x8e080014,         /* 7c: lw t0, 20(s0) */
    0x25080001,         /* 80: addiu t0, t0, 1 */
    0xae080014,         /* 84: sw t0, 20(s0) */
    0x1654ffe8,         /* 88: bne s2, s4, 2c */
    0x00000000,         /* 8c: nop */
    0xae120018,         /* 90: sw s2, 24(s0) */
    0x1000ffff,         /* 94: beq zero, zero, 94 */
    0x00000000,         /* 98: nop */
    /* CPU1 */
    0x3c108040,         /* 9c: lui s0, 0x8040 */
    0x3c11b003,         /* a0: lui s1, 0xb003 */
    0x00009025,         /* a4: or s2, zero, zero */
    0x26520001,         /* a8: addiu s2, s2, 1 */
    0x8e080004,         /* ac: lw t0, 4(s0) */
    0x1512fffe,         /* b0: bne t0, s2, ac */
    0x00000000,         /* b4: nop */
    0xae120008,         /* b8: sw s2, 8(s0) */
    0x92080000,         /* bc: lbu t0, 0(s0) */
    0x31090002,         /* c0: andi t1, t0, 0x2 */
    0x1520fffd,         /* c4: bne t1, zero, bc */
    0x00000000,         /* c8: nop */
    0x35080002,         /* cc: ori t0, t0, 0x2 */
    0xa2080000,         /* d0: sb t0, 0(s0) */
    0xae281004,         /* d4: sw t0, 4100(s1) */
    0xae12000c,         /* d8: sw s2, 12(s0) */
    0x1000fff2,         /* dc: beq zero, zero, a8 */
    0x00000000,         /* e0: nop */
};

#define TX_BURSTS       0x00
#define TX_BYTES        0x04
#define TX_LIMIT        0x08
#define TX_LATE         0x0c
#define TX_DONE         0x10
#define TX_START        0x14

static const uint32_t tx_program[] = {
    0x3c108040,         /* 00: lui s0, 0x8040 */
    0x3c11b003,         /* 04: lui s1, 0xb003 */
    0x36311000,         /* 08: ori s1, s1, 0x1000 */
    0x3c12b200,         /* 0c: lui s2, 0xb200 */
    0x8e080014,         /* 10: lw t0, 20(s0) */
    0x1100fffe,         /* 14: beq t0, zero, 10 */
    0x00000000,         /* 18: nop */
    0x8e130000,         /* 1c: lw s3, 0(s0) */
    0x8e140004,         /* 20: lw s4, 4(s0) */
    0x8e150008,         /* 24: lw s5, 8(s0) */
    0x0000b025,         /* 28: or s6, zero, zero */
    0x02804025,         /* 2c: or t0, s4, zero */
    0x2508ffff,         /* 30: addiu t0, t0, -1 */
    0x1500fffe,         /* 34: bne t0, zero, 30 */
    0xae280000,         /* 38: sw t0, 0(s1) */
    0x8e490010,         /* 3c: lw t1, 16(s2) */
    0x00005025,         /* 40: or t2, zero, zero */
    0x8e4b0010,         /* 44: lw t3, 16(s2) */
    0x8e2c0014,         /* 48: lw t4, 20(s1) */
    0x318c0060,         /* 4c: andi t4, t4, 0x60 */
    0x398c0060,         /* 50: xori t4, t4, 0x60 */
    0x11800004,         /* 54: beq t4, zero, 68 */
    0x01695823,         /* 58: subu t3, t3, t1 */
    0x02ab582b,         /* 5c: sltu t3, s5, t3 */
    0x1000fff8,         /* 60: beq zero, zero, 44 */
    0x014b5025,         /* 64: or t2, t2, t3 */
    0x2673ffff,         /* 68: addiu s3, s3, -1 */
    0x1660ffef,         /* 6c: bne s3, zero, 2c */
    0x02cab021,         /* 70: addu s6, s6, t2 */
    0xae16000c,         /* 74: sw s6, 12(s0) */
    0x24080001,         /* 78: addiu t0, zero, 1 */
    0xae080010,         /* 7c: sw t0, 16(s0) */
    0x1000ffff,         /* 80: beq zero, zero, 80 */
    0x00000000,         /* 84: nop */
};

static char *image(const uint32_t *code, unsigned words)
{
    unsigned size = 4 * words;
    g_autofree uint8_t *img = g_malloc0(64 + size);
    char *path;
    int fd = g_file_open_tmp("ingenic-uart-smp-XXXXXX", &path, NULL);

    stl_be_p(img, 0x27051956);
    stl_be_p(img + 12, size);
    stl_be_p(img + 16, PROG_LOAD);
    stl_be_p(img + 20, PROG_LOAD);
    img[28] = 5;                        /* Linux */
    img[29] = 5;                        /* MIPS */
    img[30] = 2;                        /* kernel */
    for (unsigned i = 0; i < words; i++) {
        stl_le_p(img + 64 + 4 * i, code[i]);
    }
    g_assert(write(fd, img, 64 + size) == 64 + size);
    close(fd);
    return path;
}

static uint32_t run(const char *machine, const char *img, const char *log,
                    uint32_t rounds)
{
    g_autofree char *d = log ? g_strdup_printf("-d exec -D %s -dfilter "
                                               "0x%x+4,0x%x+4", log, CPU0_IER,
                                               CPU1_IER) : g_strdup("");
    QTestState *qts = qtest_initf("-machine %s -smp 2 -m 128 -kernel %s "
                                  "-accel tcg %s", machine, img, d);
    uint32_t bad;

    qtest_writel(qts, MB_PA + MB_ROUNDS, rounds);
    qtest_writel(qts, MB_PA + MB_START, 1);
    for (int t = 0; t < 6000 &&
         qtest_readl(qts, MB_PA + MB_DONE) != rounds; t++) {
        g_usleep(10 * 1000);
    }
    g_assert_cmpuint(qtest_readl(qts, MB_PA + MB_DONE), ==, rounds);
    bad = qtest_readl(qts, MB_PA + MB_BAD);
    qtest_quit(qts);
    return bad;
}

static void test_ier_order(const void *machine)
{
    g_autofree char *img = image(program, ARRAY_SIZE(program));
    uint32_t bad = run(machine, img, NULL, ROUNDS);

    g_test_message("%u of %u rounds left UIER at the older write", bad,
                   ROUNDS);
    unlink(img);
}

static void test_ier_no_recompile(const void *machine)
{
    g_autofree char *img = image(program, ARRAY_SIZE(program));
    g_autofree char *log = NULL;
    g_autofree char *text = NULL;
    int fd = g_file_open_tmp("ingenic-uart-smp-XXXXXX", &log, NULL);

    close(fd);
    run(machine, img, log, LOGGED_ROUNDS);
    g_assert_true(g_file_get_contents(log, &text, NULL, NULL));
    g_assert_null(strstr(text, "cpu_io_recompile"));
    unlink(log);
    unlink(img);
}

/* 115200 8N1 from 24 MHz takes 2080 cycles a byte; 8 are for rounding */
static void test_tx_time(const void *machine)
{
    static const struct {
        uint32_t bursts, bytes;
    } runs[] = { { 2000, 1 }, { 40, 100 } };
    g_autofree char *img = image(tx_program, ARRAY_SIZE(tx_program));

    for (int i = 0; i < ARRAY_SIZE(runs); i++) {
        QTestState *qts = qtest_initf("-machine %s -smp 2 -m 128 -kernel %s "
                                      "-accel tcg", (const char *)machine,
                                      img);

        qtest_writel(qts, MB_PA + TX_BURSTS, runs[i].bursts);
        qtest_writel(qts, MB_PA + TX_BYTES, runs[i].bytes);
        qtest_writel(qts, MB_PA + TX_LIMIT, runs[i].bytes * 2080 + 8);
        qtest_writel(qts, MB_PA + TX_START, 1);
        for (int t = 0; t < 6000 && !qtest_readl(qts, MB_PA + TX_DONE); t++) {
            g_usleep(10 * 1000);
        }
        g_assert_cmpuint(qtest_readl(qts, MB_PA + TX_DONE), ==, 1);
        g_assert_cmpuint(qtest_readl(qts, MB_PA + TX_LATE), ==, 0);
        qtest_quit(qts);
    }
    unlink(img);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_data_func("ingenic-uart-smp/order/t40", "ingenic-t40",
                        test_ier_order);
    qtest_add_data_func("ingenic-uart-smp/order/t41", "ingenic-t41",
                        test_ier_order);
    qtest_add_data_func("ingenic-uart-smp/no-recompile/t40", "ingenic-t40",
                        test_ier_no_recompile);
    qtest_add_data_func("ingenic-uart-smp/no-recompile/t41", "ingenic-t41",
                        test_ier_no_recompile);
    qtest_add_data_func("ingenic-uart-smp/tx-time/t40", "ingenic-t40",
                        test_tx_time);
    qtest_add_data_func("ingenic-uart-smp/tx-time/t41", "ingenic-t41",
                        test_tx_time);
    return g_test_run();
}
