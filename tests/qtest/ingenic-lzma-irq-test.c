/*
 * QTest testcase for the Ingenic LZMA decompressor's interrupt (T32, T33)
 *
 * A 227-byte payload (a repeating 16-byte pattern then a ramp, both
 * generated in the test) packed in the engine's own bit-packed format.
 * The T32's driver starts a run, sees CTRL bit 0 clear, then waits for
 * the interrupt: CTRL bit 3, acknowledged by writing CTRL with it clear
 * and kept from setting by bit 2, as on a T32LQ. The T33's lines are its
 * driver's. A second stream reaches past the engine's 32 KiB window.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "qemu/host-utils.h"
#include "qemu/units.h"
#include "libqtest.h"

#define SRC         0x00100000
#define DST         0x00200000
#define CTRL        0x00
#define BS_BASE     0x04
#define BS_SIZE     0x08
#define DST_BASE    0x0c
#define OUT_LEN     0x14

static const uint8_t stream[] = {
    0x00, 0x00, 0x02, 0x00, 0xe3, 0x00, 0x00, 0x00, 0xa0, 0x31, 0x50, 0xe5,
    0x25, 0xdf, 0x88, 0x4b, 0x70, 0x98, 0x69, 0xf0, 0x55, 0x64, 0xdc, 0x0d,
    0x44, 0x6c, 0xed, 0x87, 0x0f, 0x00, 0x30, 0x30, 0x90, 0x60, 0xc0, 0x43,
    0x82, 0x0a, 0x03, 0x36, 0x3c, 0x84, 0x48, 0x90, 0xa3, 0x42, 0x8b, 0x01,
    0x33, 0x36, 0x9c, 0x78, 0xf0, 0x13, 0x22, 0x4a, 0x82, 0x34, 0x39, 0x8a,
    0x54, 0xa8, 0xd3, 0xa2, 0xcb, 0x80, 0x31, 0x33, 0x96, 0x6c, 0xd8, 0x73,
    0xe2, 0xca, 0x83, 0x37, 0x3f, 0x81, 0x42, 0x84, 0x8b, 0x12, 0x2b, 0x41,
    0xb2, 0x34, 0x99, 0x72, 0xe4, 0x2b, 0x52, 0xaa, 0x42, 0xb5, 0x3a, 0x8d,
    0x5a, 0xb4, 0xeb, 0xd2, 0x6b, 0xc0, 0xb0, 0x31
};

static void payload(uint8_t *out)
{
    for (int i = 0; i < 160; i++) {
        out[i] = (i % 16) * 37 + 11;
    }
    for (int i = 0; i < 67; i++) {
        out[160 + i] = i * 3;
    }
}

static void run_engine(QTestState *qts, uint32_t base, int irq)
{
    uint8_t want[227], got[227];

    payload(want);
    qtest_memwrite(qts, SRC, stream, sizeof(stream));
    qtest_memset(qts, DST, 0xa5, sizeof(got));
    qtest_writel(qts, base + CTRL, 1u << 31);
    qtest_writel(qts, base + CTRL, 1u << 7);
    qtest_writel(qts, base + CTRL, 1u << 1);
    qtest_writel(qts, base + BS_BASE, SRC);
    qtest_writel(qts, base + BS_SIZE, sizeof(stream));
    qtest_writel(qts, base + DST_BASE, DST);
    g_assert_false(qtest_get_irq(qts, irq));

    qtest_writel(qts, base + CTRL, 1);
    g_assert_cmphex(qtest_readl(qts, base + CTRL) & 1, ==, 0);
    g_assert_cmphex(qtest_readl(qts, base + CTRL) & (1 << 3), ==, 1 << 3);
    g_assert_true(qtest_get_irq(qts, irq));
    g_assert_cmpuint(qtest_readl(qts, base + OUT_LEN), ==, sizeof(want));
    qtest_memread(qts, DST, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), want, sizeof(want));

    /* The driver's acknowledge: CTRL written with bit 3 clear */
    qtest_writel(qts, base + CTRL, 0);
    g_assert_false(qtest_get_irq(qts, irq));
    g_assert_cmphex(qtest_readl(qts, base + CTRL) & 0xc, ==, 0);

    /* Bit 2 set masks it: the run ends without bit 3 */
    qtest_memset(qts, DST, 0xa5, sizeof(got));
    qtest_writel(qts, base + CTRL, 5);
    g_assert_cmphex(qtest_readl(qts, base + CTRL) & 0x400f, ==, 4);
    g_assert_false(qtest_get_irq(qts, irq));
    qtest_memread(qts, DST, got, sizeof(got));
    g_assert_cmpmem(got, sizeof(got), want, sizeof(want));

    /* Bit 3 written 1 raises the line, masked or not */
    qtest_writel(qts, base + CTRL, 0xc);
    g_assert_cmphex(qtest_readl(qts, base + CTRL) & 0xf, ==, 0xc);
    g_assert_true(qtest_get_irq(qts, irq));
    qtest_writel(qts, base + CTRL, 4);
    g_assert_cmphex(qtest_readl(qts, base + CTRL) & 0xf, ==, 4);
    g_assert_false(qtest_get_irq(qts, irq));
    qtest_writel(qts, base + CTRL, 8);
    g_assert_cmphex(qtest_readl(qts, base + CTRL) & 0xf, ==, 8);
    g_assert_true(qtest_get_irq(qts, irq));
    qtest_writel(qts, base + CTRL, 0);
}

static void test_irq(gconstpointer data)
{
    QTestState *qts = qtest_initf("-machine %s", (const char *)data);

    qtest_irq_intercept_in(qts, "/machine/soc/intc");
    run_engine(qts, 0x131f0000, 58);
    /* The second engine raises its own line */
    run_engine(qts, 0x131f8000, 53);
    qtest_quit(qts);
}

static uint32_t rev(uint32_t v, unsigned k)
{
    uint32_t r = 0;

    while (k--) {
        r = r << 1 | (v & 1);
        v >>= 1;
    }
    return r;
}

typedef struct {
    GByteArray *out;
    uint32_t buf;
    unsigned n;
} Bits;

static void put(Bits *b, uint32_t v, unsigned k)
{
    b->buf |= v << b->n;
    for (b->n += k; b->n >= 8; b->n -= 8) {
        uint8_t byte = b->buf;

        g_byte_array_append(b->out, &byte, 1);
        b->buf >>= 8;
    }
}

/*
 * 40 KiB of literals, then two matches of 24 bytes: from 32 KiB back, the
 * engine's whole window, and from 36 KiB back, which it takes from 4 KiB
 * back whatever dict size the header states
 */
static void test_window(void)
{
    enum { LITS = 40 * KiB, MATCH = 24, TOTAL = LITS + 2 * MATCH };
    static const uint32_t dists[] = { 32 * KiB, 36 * KiB };
    QTestState *qts = qtest_init("-machine ingenic-t32");
    g_autoptr(GByteArray) in = g_byte_array_new();
    g_autofree uint8_t *want = g_malloc(TOTAL);
    g_autofree uint8_t *got = g_malloc(TOTAL);
    Bits b = { .out = in };
    uint32_t hdr[2] = { cpu_to_le32(128 * KiB), cpu_to_le32(TOTAL) };
    uint32_t seed = 1, n = 0;

    g_byte_array_append(in, (uint8_t *)hdr, sizeof(hdr));
    while (n < LITS) {
        seed = seed * 1103515245 + 12345;
        want[n] = seed >> 16;
        put(&b, 0, 1);
        put(&b, rev(want[n++], 8), 8);
    }
    for (int i = 0; i < ARRAY_SIZE(dists); i++) {
        uint32_t d = dists[i] - 1, slot, direct, low;

        slot = (31 - clz32(d)) * 2 | extract32(d, 30 - clz32(d), 1);
        direct = slot / 2 - 1;
        low = d & MAKE_64BIT_MASK(0, direct);
        put(&b, 1, 2);                          /* a match, a new distance */
        put(&b, 3, 2);                          /* its length from 18 */
        put(&b, rev(MATCH - 18, 8), 8);
        put(&b, rev(slot, 6), 6);
        put(&b, rev(low >> 4, direct - 4), direct - 4);
        put(&b, low & 0xf, 4);
        for (int k = 0; k < MATCH; k++, n++) {
            want[n] = want[n - ((d & 0x7fff) + 1)];
        }
    }
    put(&b, 0, 7);

    qtest_memwrite(qts, SRC, in->data, in->len);
    qtest_writel(qts, 0x131f0000 + BS_BASE, SRC);
    qtest_writel(qts, 0x131f0000 + BS_SIZE, in->len);
    qtest_writel(qts, 0x131f0000 + DST_BASE, DST);
    qtest_writel(qts, 0x131f0000 + CTRL, 1);
    g_assert_cmpuint(qtest_readl(qts, 0x131f0000 + OUT_LEN), ==, TOTAL);
    qtest_memread(qts, DST, got, TOTAL);
    g_assert_cmpmem(got, TOTAL, want, TOTAL);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_data_func("ingenic/lzma-irq/t32", "ingenic-t32", test_irq);
    qtest_add_data_func("ingenic/lzma-irq/t33", "ingenic-t33", test_irq);
    qtest_add_func("ingenic/lzma-irq/t32-window", test_window);
    return g_test_run();
}
