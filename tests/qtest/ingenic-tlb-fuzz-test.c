/*
 * QTest testcase for random use of the MIPS TLB by one and two cores
 *
 * Two programs run under TCG and check themselves, tlb.c and smp.c in
 * ingenic-tlb-fuzz/ (build.sh there makes ingenic-tlb-fuzz-data.inc):
 *
 * - tlb: 24 address spaces and a kernel's pages, with ASIDs that run out and
 *   come again. It loads, stores, calls, in user mode too, across pages, in
 *   4 and 64 KiB ones, some invalid or not writable, changes the mappings
 *   and flushes them as Linux does, one or all, with wired entries at times
 *   and working sets from 4 to 256 pairs of pages. A read is right if it is
 *   what the page tables give. With the timer, interrupts must come, too.
 * - smp: each core has 20 ASIDs and shares the kernel's pages, whose changes
 *   it has the other flush by an interrupt through the CCU's mailbox. Each
 *   interrupt must arrive, however the core lets it in: EI, MTC0 or ERET.
 *
 * In move/ the program goes from one QEMU to the next as it runs, by a
 * migration to a file.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#include "ingenic-tlb-fuzz-data.inc"

#define PROG_LOAD       0x80010000
#define PARAM           0x00300000      /* the seed is the first */
#define RESULT          0x00300040
#define PASS            0x600d

#define TIMER           1

typedef struct {
    const char *machine;
    const char *args;
    uint32_t entries;           /* of the VTLB and the FTLB */
    uint32_t inval;             /* what else a flush sets in EntryHi */
    uint32_t flags, ops, asids; /* asids: 0 for a random number each time */
    bool smp, move;
} Run;

static char *image(const uint32_t *prog, size_t size)
{
    g_autofree uint8_t *img = g_malloc0(64 + size);
    char *path;
    int fd = g_file_open_tmp("ingenic-tlb-fuzz-XXXXXX", &path, NULL);

    for (size_t i = 0; i < size / 4; i++) {
        stl_le_p(img + 64 + 4 * i, prog[i]);
    }
    stl_be_p(img, 0x27051956);
    stl_be_p(img + 12, size);
    stl_be_p(img + 16, PROG_LOAD);
    stl_be_p(img + 20, PROG_LOAD);
    img[28] = 5;                        /* Linux */
    img[29] = 5;                        /* MIPS */
    img[30] = 2;                        /* kernel */
    g_assert(write(fd, img, 64 + size) == 64 + size);
    close(fd);
    return path;
}

static void wait_status(QTestState *qts, const char *query, const char *want)
{
    for (int i = 0; i < 60000; i++) {
        QDict *r = qtest_qmp_assert_success_ref(qts, "{ 'execute': %s }",
                                                query);
        const char *s = qdict_get_try_str(r, "status") ?: "";
        bool done = !strcmp(s, want);

        g_assert_cmpstr(s, !=, "failed");
        qobject_unref(r);
        if (done) {
            return;
        }
        g_usleep(1000);
    }
    g_assert_not_reached();
}

static QTestState *move(QTestState *qts, const char *args)
{
    g_autofree char *path = NULL;
    g_autofree char *uri = NULL;
    int fd = g_file_open_tmp("ingenic-tlb-fuzz-XXXXXX", &path, NULL);

    close(fd);
    uri = g_strdup_printf("file:%s", path);
    qtest_qmp_assert_success(qts, "{ 'execute': 'stop' }");
    qtest_qmp_assert_success(qts, "{ 'execute': 'migrate', 'arguments': "
                             "{ 'uri': %s } }", uri);
    wait_status(qts, "query-migrate", "completed");
    qtest_quit(qts);
    qts = qtest_initf("%s -incoming %s", args, uri);
    wait_status(qts, "query-status", "paused");
    unlink(path);
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
    return qts;
}

static void test_fuzz(const void *data)
{
    const Run *r = data;
    g_autofree char *img = r->smp ? image(smp_prog, sizeof(smp_prog))
                                  : image(tlb_prog, sizeof(tlb_prog));
    g_autofree char *args = g_strdup_printf("-machine %s -m 128 -kernel %s "
                                            "-accel tcg -S %s", r->machine,
                                            img, r->args);
    QTestState *qts = qtest_init(args);
    uint32_t param[] = {
        g_test_rand_int(), r->entries, r->inval, r->flags, r->ops, r->asids,
    };
    uint32_t state = 0;

    for (int i = 0; i < ARRAY_SIZE(param); i++) {
        qtest_writel(qts, PARAM + 4 * i, param[i]);
    }
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");
    for (int i = 0; i < 18000 && !state; i++) {
        g_usleep(10 * 1000);
        state = qtest_readl(qts, RESULT);
        if (r->move && !state && !(i % 20)) {
            qts = move(qts, args);
        }
    }
    if (state != PASS) {
        uint32_t w[13];
        char what[64] = "no end";

        for (int i = 0; i < ARRAY_SIZE(w); i++) {
            w[i] = qtest_readl(qts, RESULT + 4 * i);
        }
        if (state) {
            qtest_memread(qts, w[1] & 0x1fffffff, what, sizeof(what) - 1);
            what[sizeof(what) - 1] = 0;
        }
        g_test_message("seed 0x%x, after %u: %s at 0x%x: got 0x%x, not 0x%x "
                       "(0x%x 0x%x 0x%x 0x%x)", param[0], w[12], what, w[2],
                       w[3], w[4], w[5], w[6], w[7], w[8]);
    }
    g_assert_cmphex(state, ==, PASS);
    qtest_quit(qts);
    unlink(img);
}

int main(int argc, char **argv)
{
    static const struct {
        const char *path;
        Run run;
    } runs[] = {
        { "t31", { "ingenic-t31", "", 32, 0, 0, 300000 } },
        { "t31-no-shadow", {
            "ingenic-t31", "-global mips-cpu.tlb-shadow=off", 32, 0, 0, 100000,
        } },
        { "t31-timer", { "ingenic-t31", "", 32, 0, TIMER, 200000 } },
        { "t31-asids", { "ingenic-t31", "", 32, 0, 0, 200000, 5 } },
        { "t40", { "ingenic-t40", "", 288, 1 << 10, 0, 200000 } },
        { "t40-asids", { "ingenic-t40", "", 288, 1 << 10, 0, 200000, 6 } },
        { "smp/t40", {
            "ingenic-t40", "-smp 2", .ops = 1000000, .smp = true,
        } },
        { "smp/t41", {
            "ingenic-t41", "-smp 2", .ops = 1000000, .smp = true,
        } },
        { "smp/a1", {
            "ingenic-a1", "-smp 2", .ops = 1000000, .smp = true,
        } },
        { "move/t31", {
            "ingenic-t31", "", 32, 0, TIMER, 100000, .move = true,
        } },
        { "move/t40", {
            "ingenic-t40", "", 288, 1 << 10, 0, 100000, .move = true,
        } },
        { "move/smp-t40", {
            "ingenic-t40", "-smp 2", .ops = 500000, .smp = true, .move = true,
        } },
    };

    g_test_init(&argc, &argv, NULL);
    for (int i = 0; i < ARRAY_SIZE(runs); i++) {
        g_autofree char *path = g_strdup_printf("ingenic-tlb-fuzz/%s",
                                                runs[i].path);

        qtest_add_data_func(path, &runs[i].run, test_fuzz);
    }
    return g_test_run();
}
