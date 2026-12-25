/*
 * QTest testcase for the SPI slave of the T32 and T33 (SSI_SLV)
 *
 * SSI0 is the master, its CE1 on the slave through an ingenic-sslv-port.
 * The slave is set up as the vendor's sample driver does it; what comes out
 * is what went in at the other end, worked out here. The reset values are a
 * T40NN's and a T41NQ's, which have the same block.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "libqtest.h"

#define SSI0            0x10043000
#define SSI_DR          0x00
#define SSI_CR0         0x04
#define SSI_CR1         0x08
#define SSI_SR          0x0c
#define CR0_SSIE        BIT(15)
#define CR0_FSEL        BIT(6)
#define CR0_FLUSH       (BIT(2) | BIT(1))
#define SR_BUSY         BIT(6)
#define SR_RFE          BIT(4)

#define SSLV            0x10044000
#define CTRL            0x00
#define RXC             0x04
#define TXC             0x08
#define RXD             0x0c
#define TXD             0x10
#define RXN             0x14
#define TXN             0x18
#define FLR             0x1c

#define CS_DIS          BIT(31)
#define LOOP            BIT(30)
#define CS_SW_EN        BIT(29)
#define TX_WRFLAG       BIT(23)
#define TX_RDEMPTY      BIT(22)
#define TX_WRFULL       BIT(21)
#define TX_EMPTY        BIT(20)
#define TX_FULL         BIT(19)
#define RX_RDFLAG       BIT(18)
#define RX_RDEMPTY      BIT(16)
#define RX_WRFULL       BIT(15)
#define RX_EMPTY        BIT(14)
#define RX_FULL         BIT(13)
#define RESET(n)        ((n) << 7)
#define IRQ             BIT(6)
#define IRQ_MASK        BIT(4)
#define TX_EN           BIT(1)
#define RX_EN           BIT(0)

#define XC_ALL_MASKED   (0x3fu << 26)
#define XC_RDFLAG_MASK  BIT(29)
#define XC(endian, bits, rdthr, wrthr) \
    ((endian) << 22 | (bits) << 16 | (rdthr) << 8 | (wrthr))

#define INTC_ICSR       0x10001000
#define INTC_SSLV       BIT(14)

#define PDMA            0x13420000
#define MEM             0x00200000

static uint32_t rd(QTestState *qts, uint32_t reg)
{
    return qtest_readl(qts, SSLV + reg);
}

static void wr(QTestState *qts, uint32_t reg, uint32_t v)
{
    qtest_writel(qts, SSLV + reg, v);
}

static bool irq(QTestState *qts)
{
    return qtest_readl(qts, INTC_ICSR) & INTC_SSLV;
}

static QTestState *start(const char *machine)
{
    return qtest_initf("-machine %s -device ingenic-sslv-port,bus=ssi0,cs=1",
                       machine);
}

/* n frames through SSI0 under one CE1 */
static void master(QTestState *qts, int endian, int bits, const uint32_t *tx,
                   uint32_t *rx, int n)
{
    uint32_t cr0 = CR0_SSIE | CR0_FSEL | endian << 18 | endian << 16;

    qtest_writel(qts, SSI0 + SSI_CR1, (bits - 2) << 3);
    qtest_writel(qts, SSI0 + SSI_CR0, cr0 | CR0_FLUSH);
    qtest_writel(qts, SSI0 + SSI_CR0, cr0);
    for (int i = 0; i < n; i++) {
        qtest_writel(qts, SSI0 + SSI_DR, tx ? tx[i] : 0);
    }
    qtest_clock_step(qts, 10 * 1000 * 1000);
    g_assert_cmphex(qtest_readl(qts, SSI0 + SSI_SR) & SR_BUSY, ==, 0);
    for (int i = 0; i < n; i++) {
        uint32_t v;

        g_assert_cmphex(qtest_readl(qts, SSI0 + SSI_SR) & SR_RFE, ==, 0);
        v = qtest_readl(qts, SSI0 + SSI_DR);
        if (rx) {
            rx[i] = v;
        }
    }
}

static void slave_reset(QTestState *qts)
{
    wr(qts, CTRL, LOOP | RESET(10) | IRQ_MASK);
    g_assert_cmphex(rd(qts, CTRL) & RESET(0x3f), ==, 0);
    wr(qts, CTRL, IRQ_MASK);
}

static void test_reset(gconstpointer data)
{
    QTestState *qts = qtest_initf("-machine %s", (const char *)data);

    for (uint32_t at = 0; at < 0x1000; at += 0x100) {
        g_assert_cmphex(rd(qts, at + CTRL), ==, 0x40945e80);
        g_assert_cmphex(rd(qts, at + FLR), ==, 0x00800080);
        g_assert_cmphex(rd(qts, at + RXC), ==, 0);
        g_assert_cmphex(rd(qts, at + 0x20), ==, 0);
    }
    g_assert_false(irq(qts));
    qtest_quit(qts);
}

/* The sample driver's receive setup, 32 bytes by spidev_test, its handler */
static void test_receive(gconstpointer data)
{
    QTestState *qts = start(data);
    uint32_t tx[33];

    slave_reset(qts);
    wr(qts, RXC, XC_ALL_MASKED | XC(3, 8, 32, 0));
    wr(qts, TXC, XC_ALL_MASKED | XC(3, 8, 0, 4));
    wr(qts, RXN, 32);
    wr(qts, TXN, 4);
    wr(qts, RXC, rd(qts, RXC) & ~XC_RDFLAG_MASK);
    wr(qts, CTRL, CS_DIS | CS_SW_EN | TX_EN | RX_EN);
    g_assert_cmphex(rd(qts, CTRL) & (IRQ | RX_RDFLAG), ==, 0);

    for (int i = 0; i < 33; i++) {
        tx[i] = 0x5a ^ (i * 7);
    }
    master(qts, 0, 8, tx, NULL, 31);
    g_assert_cmphex(rd(qts, FLR), ==, 0x00801f61);
    g_assert_cmphex(rd(qts, CTRL) & (RX_RDFLAG | RX_EMPTY | IRQ), ==, 0);
    g_assert_cmphex(rd(qts, CTRL) & TX_RDEMPTY, ==, TX_RDEMPTY);
    g_assert_false(irq(qts));
    master(qts, 0, 8, tx + 31, NULL, 1);
    g_assert_cmphex(rd(qts, CTRL) & (RX_RDFLAG | IRQ), ==, RX_RDFLAG | IRQ);
    g_assert_true(irq(qts));

    /* Masked and cleared; then unmasked, the FIFO as it was: no new one */
    wr(qts, CTRL, (rd(qts, CTRL) | IRQ_MASK) & ~IRQ);
    g_assert_false(irq(qts));
    wr(qts, CTRL, rd(qts, CTRL) & ~IRQ_MASK);
    g_assert_cmphex(rd(qts, CTRL) & (RX_RDFLAG | IRQ), ==, RX_RDFLAG);
    g_assert_false(irq(qts));
    /* Unmasking a flag that stands is a new one */
    wr(qts, TXC, rd(qts, TXC) & ~BIT(27));
    g_assert_true(irq(qts));

    for (int i = 0; i < 32; i++) {
        g_assert_cmphex(rd(qts, RXN), ==, 32 - i);
        g_assert_cmphex(rd(qts, RXD), ==, tx[i]);
    }
    g_assert_cmphex(rd(qts, CTRL) & (RX_EMPTY | RX_RDEMPTY), ==, RX_EMPTY);
    rd(qts, RXD);
    g_assert_cmphex(rd(qts, CTRL) & RX_RDEMPTY, ==, RX_RDEMPTY);
    slave_reset(qts);
    g_assert_cmphex(rd(qts, CTRL) & (RX_RDEMPTY | TX_RDEMPTY), ==, 0);
    qtest_quit(qts);
}

/* Full FIFOs, and the words lost past them */
static void test_full(gconstpointer data)
{
    QTestState *qts = start(data);
    uint32_t tx[128], rx[128];

    slave_reset(qts);
    wr(qts, RXC, XC_ALL_MASKED | XC(0, 16, 1, 0));
    wr(qts, TXC, XC_ALL_MASKED | XC(0, 16, 0, 1));
    wr(qts, RXN, 1000);
    wr(qts, TXN, 1000);
    wr(qts, CTRL, IRQ_MASK | RX_EN | TX_EN);
    for (int i = 0; i < 129; i++) {
        g_assert_cmphex(rd(qts, CTRL) & (TX_FULL | TX_WRFLAG), ==,
                        i < 128 ? TX_WRFLAG : TX_FULL);
        g_assert_cmphex(rd(qts, CTRL) & TX_WRFULL, ==, 0);
        wr(qts, TXD, 0xa000 + i);
    }
    g_assert_cmphex(rd(qts, CTRL) & TX_WRFULL, ==, TX_WRFULL);
    g_assert_cmphex(rd(qts, TXN), ==, 1000 - 128);
    for (int i = 0; i < 128; i++) {
        tx[i] = 0x1234 + i;
    }
    master(qts, 0, 16, tx, rx, 128);
    for (int i = 0; i < 128; i++) {
        g_assert_cmphex(rx[i], ==, 0xa000 + i);
    }
    g_assert_cmphex(rd(qts, CTRL) & (RX_FULL | RX_WRFULL | TX_EMPTY |
                                     TX_RDEMPTY), ==, RX_FULL | TX_EMPTY);
    master(qts, 0, 16, tx, rx, 1);
    g_assert_cmphex(rx[0], ==, 0);
    g_assert_cmphex(rd(qts, CTRL) & (RX_WRFULL | TX_RDEMPTY), ==,
                    RX_WRFULL | TX_RDEMPTY);
    for (int i = 0; i < 128; i++) {
        g_assert_cmphex(rd(qts, RXD), ==, 0x1234 + i);
    }
    qtest_quit(qts);
}

/* Every width and byte order, both ways at once, and the slave's loop */
static void test_formats(gconstpointer data)
{
    static const uint8_t widths[] = { 4, 7, 8, 13, 16, 24, 31, 32 };
    QTestState *qts = start(data);

    for (int w = 0; w < ARRAY_SIZE(widths); w++) {
        int bits = widths[w];

        for (int endian = 0; endian < (bits % 8 ? 1 : 4); endian++) {
            uint32_t mask = MAKE_64BIT_MASK(0, bits);
            uint32_t tx[2] = { 0x92c4e817 & mask, 0x5ba7061d & mask };
            uint32_t st[2] = { 0xe1d23b48 & mask, 0x374f8aa5 & mask };
            uint32_t rx[2];

            for (int loop = 0; loop < 2; loop++) {
                slave_reset(qts);
                wr(qts, RXC, XC_ALL_MASKED | XC(endian, bits, 0, 0));
                wr(qts, TXC, XC_ALL_MASKED | XC(endian, bits, 0, 0));
                wr(qts, RXN, 2);
                wr(qts, TXN, 2);
                wr(qts, CTRL, IRQ_MASK | RX_EN | TX_EN | (loop ? LOOP : 0));
                wr(qts, TXD, st[0]);
                wr(qts, TXD, st[1]);
                master(qts, endian, bits, tx, rx, 2);
                g_assert_cmphex(rx[0], ==, st[0]);
                g_assert_cmphex(rx[1], ==, st[1]);
                g_assert_cmphex(rd(qts, RXD), ==, loop ? st[0] : tx[0]);
                g_assert_cmphex(rd(qts, RXD), ==, loop ? st[1] : tx[1]);
            }
        }
    }

    /* Four bytes of the master's in one word of the slave's */
    for (int endian = 0; endian < 4; endian += 3) {
        uint32_t tx[4] = { 0x11, 0x22, 0x33, 0x44 };

        slave_reset(qts);
        wr(qts, RXC, XC_ALL_MASKED | XC(endian, 32, 0, 0));
        wr(qts, CTRL, IRQ_MASK | RX_EN);
        master(qts, 0, 8, tx, NULL, 4);
        g_assert_cmphex(rd(qts, FLR), ==, 0x0080017f);
        g_assert_cmphex(rd(qts, RXD), ==, endian ? 0x44332211 : 0x11223344);
    }
    qtest_quit(qts);
}

/* CE ends a frame cut short, unless the slave does without it */
static void test_chip_select(gconstpointer data)
{
    QTestState *qts = start(data);
    uint32_t tx[2] = { 0xab, 0xcd };

    for (int dis = 0; dis < 2; dis++) {
        slave_reset(qts);
        wr(qts, RXC, XC_ALL_MASKED | XC(0, 16, 0, 0));
        wr(qts, CTRL, IRQ_MASK | RX_EN | (dis ? CS_DIS | CS_SW_EN : 0));
        master(qts, 0, 8, tx, NULL, 1);
        g_assert_cmphex(rd(qts, FLR), ==, 0x00800080);
        master(qts, 0, 8, tx + 1, NULL, 1);
        g_assert_cmphex(rd(qts, FLR), ==, dis ? 0x0080017f : 0x00800080);
        if (dis) {
            g_assert_cmphex(rd(qts, RXD), ==, 0xabcd);
        }
    }
    qtest_quit(qts);
}

static void pdma_start(QTestState *qts, bool rx, int words)
{
    uint32_t ch = PDMA + 0x20 * rx;

    qtest_writel(qts, PDMA + 0x1000, 1);
    qtest_writel(qts, ch + 0x10, 0);
    qtest_writel(qts, ch + 0x00, rx ? SSLV + RXD : MEM);
    qtest_writel(qts, ch + 0x04, rx ? MEM + 0x1000 : SSLV + TXD);
    qtest_writel(qts, ch + 0x08, words * 4);
    qtest_writel(qts, ch + 0x0c, rx ? 0x19 : 0x18);
    /* 16 bytes a request, 32-bit ports, the memory side counting up */
    qtest_writel(qts, ch + 0x14, (rx ? BIT(22) : BIT(23)) | 6 << 16 | 7 << 8);
    qtest_writel(qts, ch + 0x10, BIT(31) | BIT(0));
}

static uint32_t pdma_status(QTestState *qts, bool rx)
{
    return qtest_readl(qts, PDMA + 0x20 * rx + 0x10) & BIT(3);
}

static void test_dma(gconstpointer data)
{
    QTestState *qts = start(data);
    uint32_t tx[32], rx[32];

    for (int i = 0; i < 32; i++) {
        tx[i] = 0x01020304 * (i + 1);
        qtest_writel(qts, MEM + 4 * i, 0x9e3779b9 * (i + 1));
    }
    slave_reset(qts);
    wr(qts, RXC, XC_ALL_MASKED | XC(0, 32, 4, 0));
    wr(qts, TXC, XC_ALL_MASKED | XC(0, 32, 0, 4));
    pdma_start(qts, false, 32);
    pdma_start(qts, true, 32);
    g_assert_cmphex(pdma_status(qts, false), ==, 0);
    wr(qts, RXN, 32);
    wr(qts, TXN, 32);
    wr(qts, CTRL, IRQ_MASK | RX_EN | TX_EN);
    g_assert_cmphex(pdma_status(qts, false), ==, BIT(3));
    g_assert_cmphex(rd(qts, FLR), ==, 0x20600080);
    g_assert_cmphex(rd(qts, TXN), ==, 0);
    master(qts, 0, 32, tx, rx, 32);
    g_assert_cmphex(pdma_status(qts, true), ==, BIT(3));
    for (int i = 0; i < 32; i++) {
        g_assert_cmphex(rx[i], ==, 0x9e3779b9 * (i + 1));
        g_assert_cmphex(qtest_readl(qts, MEM + 0x1000 + 4 * i), ==, tx[i]);
    }
    g_assert_cmphex(rd(qts, RXN), ==, 0);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    static const char *const machines[] = { "ingenic-t32", "ingenic-t33" };
    static const struct {
        const char *name;
        void (*fn)(gconstpointer data);
    } tests[] = {
        { "reset", test_reset },
        { "receive", test_receive },
        { "full", test_full },
        { "formats", test_formats },
        { "chip-select", test_chip_select },
        { "dma", test_dma },
    };

    g_test_init(&argc, &argv, NULL);
    for (int m = 0; m < ARRAY_SIZE(machines); m++) {
        for (int t = 0; t < ARRAY_SIZE(tests); t++) {
            g_autofree char *path = g_strdup_printf("/ingenic-sslv/%s/%s",
                                                    machines[m] + 8,
                                                    tests[t].name);

            qtest_add_data_func(path, machines[m], tests[t].fn);
        }
    }
    return g_test_run();
}
