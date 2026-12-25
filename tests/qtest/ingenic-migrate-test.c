/*
 * QTest testcase for saving and loading an Ingenic machine
 *
 * Each machine saves its state to a file and a second QEMU of the same
 * machine loads it: what the guest left in the interrupt controller, the
 * GPIO masks, the OS timer's enables and compare must read back the same
 * there. qtest's virtual clock starts at 0 in each QEMU, so the counts are
 * left to the boots of the regression's snap suite. A program run under TCG
 * is moved the same way, too, to find the CPU's state whole, and a T33 with
 * jobs under way in its AES engine, SPI slave and ISP's LDC.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#define GPIO_PXMSK      0x10010020
#define GPIO_PXMSKC     0x10010028
#define INTC_IMR        0x04
#define INTC_IMCR       0x0c

typedef struct MigrateCase {
    const char *machine;
    uint32_t intc;
    uint32_t ost_dfr;           /* the OS timer's compare */
    uint32_t count;             /* a free-running count, its low word */
    uint32_t count_en;          /* TESR, which starts it, or 0: it runs */
} MigrateCase;

static const MigrateCase cases[] = {
    { "ingenic-t10", 0x10001000, 0x12000014, 0x12000020, 0x12000034 },
    { "ingenic-t20", 0x10001000, 0x12000014, 0x12000020, 0x12000034 },
    { "ingenic-t21", 0x10001000, 0x12000014, 0x12000020, 0x12000034 },
    { "ingenic-t23", 0x10001000, 0x12000014, 0x12000020, 0x12000034 },
    { "ingenic-t30", 0x10001000, 0x12000014, 0x12000020, 0x12000034 },
    { "ingenic-t31", 0x10001000, 0x12000014, 0x12000020, 0x12000034 },
    { "ingenic-t32", 0x10001000, 0x12000014, 0x12000020, 0x12000034 },
    { "ingenic-t33", 0x10001000, 0x12000014, 0x12000020, 0x12000034 },
    { "ingenic-t40", 0x10001000, 0x12100014, 0x12000010, 0 },
    { "ingenic-t41", 0x10001000, 0x12100014, 0x12000010, 0 },
    { "ingenic-a1", 0x12300000, 0x12100014, 0x12000010, 0 },
};

static void wait_status(QTestState *qts, const char *key, const char *busy)
{
    for (int i = 0; i < 6000; i++) {
        QDict *rsp = qtest_qmp(qts, "{ 'execute': %s }", key);
        QDict *ret = qdict_get_qdict(rsp, "return");
        const char *st = qdict_get_try_str(ret, "status");
        bool done = st && strcmp(st, busy) && strcmp(st, "setup") &&
                    strcmp(st, "device");

        if (done) {
            g_assert_cmpstr(st, !=, "failed");
            qobject_unref(rsp);
            return;
        }
        qobject_unref(rsp);
        g_usleep(10000);
    }
    g_assert_not_reached();
}

static void test_migrate(const void *data)
{
    const MigrateCase *c = data;
    g_autofree char *path = g_strdup_printf("%s/ingenic-migrate-%d.state",
                                            g_get_tmp_dir(), getpid());
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    QTestState *src, *dst;
    uint32_t count, dfr;

    src = qtest_initf("-machine %s", c->machine);
    if (c->count_en) {
        qtest_writel(src, c->count_en, 1u << 1);      /* T2 */
    }
    qtest_writel(src, c->intc + INTC_IMCR, 0x00010001);
    qtest_writel(src, GPIO_PXMSKC, 0x0000f00f);
    qtest_writel(src, c->ost_dfr, 0x123456);
    dfr = qtest_readl(src, c->ost_dfr);
    qtest_clock_step(src, 50 * 1000 * 1000);
    count = qtest_readl(src, c->count);
    g_assert_cmpuint(count, !=, 0);

    qtest_qmp_assert_success(src, "{ 'execute': 'stop' }");
    qtest_qmp_assert_success(src, "{ 'execute': 'migrate', 'arguments': "
                             "{ 'uri': %s } }", uri);
    wait_status(src, "query-migrate", "active");

    dst = qtest_initf("-machine %s -incoming %s", c->machine, uri);
    wait_status(dst, "query-status", "inmigrate");
    g_assert_cmphex(qtest_readl(dst, c->intc + INTC_IMR), ==,
                    qtest_readl(src, c->intc + INTC_IMR));
    g_assert_cmphex(qtest_readl(dst, c->intc + INTC_IMR) & 0x00010001, ==, 0);
    g_assert_cmphex(qtest_readl(dst, GPIO_PXMSK), ==,
                    qtest_readl(src, GPIO_PXMSK));
    g_assert_cmphex(qtest_readl(dst, c->ost_dfr), ==, dfr);
    if (c->count_en) {
        g_assert_cmphex(qtest_readl(dst, 0x12000004), ==, 1u << 1); /* TER */
    }

    qtest_quit(dst);
    qtest_quit(src);
    unlink(path);
}

/*
 * A loop whose branch is the last word of a page: its delay slot is in a
 * block of its own, and a CPU stopped before that must still take the branch
 * once loaded elsewhere.
 */
static void test_delay_slot(void)
{
    static const struct {
        uint32_t addr, insn;
    } prog[] = {
        { 0x10000, 0x08004400 },        /* j 0x80011000 */
        { 0x10004, 0x3c118020 },        /* lui s1,0x8020 */
        { 0x11000, 0x080047ff },        /* j 0x80011ffc */
        { 0x11004, 0xae300000 },        /* sw s0,0(s1) */
        { 0x11ffc, 0x08004400 },        /* j 0x80011000 */
        { 0x12000, 0x26100001 },        /* addiu s0,s0,1 */
        { 0x12004, 0xae310004 },        /* sw s1,4(s1): not to be reached */
        { 0x12008, 0x1000ffff },        /* b . */
        { 0x1200c, 0 },
    };
    g_autofree char *path = g_strdup_printf("%s/ingenic-migrate-%d.state",
                                            g_get_tmp_dir(), getpid());
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    g_autofree char *img = NULL;
    g_autofree char *args = NULL;
    uint8_t *file = g_malloc0(64 + 0x2010);
    uint32_t count, last = 0;
    QTestState *qts;
    int fd = g_file_open_tmp("ingenic-migrate-XXXXXX", &img, NULL);

    stl_be_p(file, 0x27051956);
    stl_be_p(file + 12, 0x2010);
    stl_be_p(file + 16, 0x80010000);
    stl_be_p(file + 20, 0x80010000);
    file[28] = 5;                       /* Linux */
    file[29] = 5;                       /* MIPS */
    file[30] = 2;                       /* kernel */
    for (int i = 0; i < ARRAY_SIZE(prog); i++) {
        stl_le_p(file + 64 + prog[i].addr - 0x10000, prog[i].insn);
    }
    g_assert(write(fd, file, 64 + 0x2010) == 64 + 0x2010);
    close(fd);
    g_free(file);
    args = g_strdup_printf("-machine ingenic-t31 -m 64 -kernel %s -accel tcg",
                           img);

    qts = qtest_init(args);
    for (int i = 0; i < 12; i++) {
        g_usleep(20 * 1000);
        qtest_qmp_assert_success(qts, "{ 'execute': 'stop' }");
        count = qtest_readl(qts, 0x200000);
        g_assert_cmphex(qtest_readl(qts, 0x200004), ==, 0);
        g_assert_cmpuint(count, !=, last);
        last = count;
        qtest_qmp_assert_success(qts, "{ 'execute': 'migrate', 'arguments': "
                                 "{ 'uri': %s } }", uri);
        wait_status(qts, "query-migrate", "active");
        qtest_quit(qts);
        qts = qtest_initf("%s -incoming %s", args, uri);
        wait_status(qts, "query-status", "inmigrate");
        qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
    }
    qtest_quit(qts);
    unlink(path);
    unlink(img);
}

#define T33_AES         0x13430000
#define T33_SSLV        0x10044000
#define T33_ISP_LDC     0x13327000
#define T33_SRC         0x00100000
#define T33_DST         0x00200000

/*
 * An AES DMA that waits for its next source segment, words in the slave's
 * TX FIFO and an LDC rotation not yet done all end right once moved
 */
static void test_t33_jobs(void)
{
    static const uint8_t want[16] = {       /* AES-128 of zeros, key 0 */
        0x66, 0xe9, 0x4b, 0xd4, 0xef, 0x8a, 0x2c, 0x3b,
        0x88, 0x4c, 0xfa, 0x59, 0xca, 0x34, 0x2b, 0x2e,
    };
    g_autofree char *path = g_strdup_printf("%s/ingenic-migrate-%d.state",
                                            g_get_tmp_dir(), getpid());
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    QTestState *src = qtest_init("-machine ingenic-t33"), *dst;
    uint8_t out[32];

    qtest_writel(src, 0x10000020, 0);                   /* CLKGR0 */
    qtest_memset(src, T33_SRC, 0, 0x2000);
    qtest_writel(src, T33_AES + 0x00, 1 << 10 | 1);     /* CLR */
    qtest_writel(src, T33_AES + 0x00, 3 << 12 | 1 << 8 | 1);
    for (int i = 0; i < 4; i++) {
        qtest_writel(src, T33_AES + 0x28, 0);
    }
    qtest_writel(src, T33_AES + 0x00, 3 << 12 | 1 << 8 | 1 << 2 | 1);
    qtest_writel(src, T33_AES + 0x0c, T33_SRC);
    qtest_writel(src, T33_AES + 0x10, 6);
    qtest_writel(src, T33_AES + 0x14, T33_DST);
    qtest_writel(src, T33_AES + 0x18, 8);
    qtest_writel(src, T33_AES + 0x1c, 2);
    qtest_writel(src, T33_AES + 0x00, 3 << 12 | 1 << 9 | 1 << 8 | 1);
    g_assert_cmphex(qtest_readl(src, T33_AES + 0x04), ==, 0);

    qtest_writel(src, T33_SSLV + 0x00, 10 << 7);        /* reset */
    qtest_writel(src, T33_SSLV + 0x18, 5);
    qtest_writel(src, T33_SSLV + 0x10, 0x1234);
    qtest_writel(src, T33_SSLV + 0x10, 0x5678);

    qtest_writel(src, T33_ISP_LDC + 0x40, 2);           /* rotation, by 0 */
    qtest_writel(src, T33_ISP_LDC + 0x44, 32 << 16 | 32);
    qtest_writel(src, T33_ISP_LDC + 0x48, 32 << 16 | 32);
    for (int i = 0; i < 4; i++) {
        qtest_writel(src, T33_ISP_LDC + 0x4c + 8 * i,
                     T33_SRC + 0x4000 + 0x1000 * i);
        qtest_writel(src, T33_ISP_LDC + 0x50 + 8 * i, 32);
    }
    qtest_writel(src, T33_ISP_LDC + 0x24, 1);
    g_assert_cmphex(qtest_readl(src, T33_ISP_LDC + 0x80), ==, 0);

    qtest_qmp_assert_success(src, "{ 'execute': 'stop' }");
    qtest_qmp_assert_success(src, "{ 'execute': 'migrate', 'arguments': "
                             "{ 'uri': %s } }", uri);
    wait_status(src, "query-migrate", "active");
    dst = qtest_initf("-machine ingenic-t33 -incoming %s", uri);
    wait_status(dst, "query-status", "inmigrate");
    qtest_qmp_assert_success(dst, "{ 'execute': 'cont' }");

    g_assert_cmphex(qtest_readl(dst, T33_AES + 0x04), ==, 0);
    qtest_writel(dst, T33_AES + 0x0c, T33_SRC + 0x1000);
    qtest_writel(dst, T33_AES + 0x10, 2);
    g_assert_cmphex(qtest_readl(dst, T33_AES + 0x04), ==, 3);
    qtest_memread(dst, T33_DST, out, sizeof(out));
    g_assert_cmpmem(out, 16, want, 16);
    g_assert_cmpmem(out + 16, 16, want, 16);

    g_assert_cmphex(qtest_readl(dst, T33_SSLV + 0x1c), ==, 0x027e0080);
    g_assert_cmphex(qtest_readl(dst, T33_SSLV + 0x18), ==, 3);

    g_assert_cmphex(qtest_readl(dst, T33_ISP_LDC + 0x80), ==, 0);
    qtest_clock_step(dst, 1000000);
    g_assert_cmphex(qtest_readl(dst, T33_ISP_LDC + 0x80), ==, 1);

    qtest_quit(dst);
    qtest_quit(src);
    unlink(path);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("ingenic/migrate/delay-slot", test_delay_slot);
    qtest_add_func("ingenic/migrate/t33-jobs", test_t33_jobs);
    for (int i = 0; i < ARRAY_SIZE(cases); i++) {
        g_autofree char *name = g_strdup_printf("ingenic/migrate/%s",
                                                cases[i].machine + 8);

        qtest_add_data_func(name, &cases[i], test_migrate);
    }
    return g_test_run();
}
