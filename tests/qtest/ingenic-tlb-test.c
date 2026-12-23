/*
 * QTest testcase for what QEMU keeps of the MIPS TLB behind the guest's back
 *
 * QEMU goes on using guest TLB entries that TLBWR has replaced (shadow
 * entries) and keeps its own entries of the ASIDs the guest left. A guest
 * must not be able to tell. A program run under TCG takes a random list of
 * operations: loads, stores and calls through pages mapped in 12 ASIDs by
 * its refill handler, ASID changes, page table changes with a flush of the
 * page (TLBP, TLBWI) or of the whole TLB (TLBWI to every entry), accesses to
 * a device in the middle of a block, interrupts let in by MTC0 Status and
 * EI, and the same FPU instructions with Status.CU1 on and off. It logs what
 * it read, and this file works out what that must be.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"

#define PROG_LOAD       0x80010000
#define PROG_ERR        0x00200004      /* Cause, EPC, BadVAddr */
#define PROG_DONE       0x00201000
#define TABLES          0x00400000      /* 4 KiB per ASID, EntryLo pairs */
#define OPS             0x00500000
#define LOG             0x00a00000
#define PAGES           0x01000000

#define VA              0x00400000
#define CODE            0x800           /* jr ra; ori v0, zero, x */
#define TCU_TDFR0       0xb0002040

#define NR_ASIDS        12              /* more than QEMU keeps */
#define NR_PAIRS        256
#define NR_GLOBAL       32              /* the last pairs, in every ASID */
#define NR_PAGES        1024
#define NR_OPS          60000

enum {
    OP_END, OP_READ, OP_WRITE, OP_ASID, OP_PTE, OP_PAGE, OP_ALL, OP_CALL,
    OP_IO, OP_IRQ, OP_CU1,
};

static const uint32_t prog[] = {
    0x3c081000,                 /* lui t0,0x1000 */
    0x40886000,                 /* mtc0 t0,c0_status */
    0x40802800,                 /* mtc0 zero,c0_pagemask */
    0x40803000,                 /* mtc0 zero,c0_wired */
    0x000000c0,                 /* ehb */
    0x3c098001,                 /* lui t1,0x8001 */
    0x3529025c,                 /* ori t1,t1,0x25c */
    0x3c0a8000,                 /* lui t2,0x8000 */
    0x252b0044,                 /* addiu t3,t1,68 */
    0x8d280000,                 /* lw t0,0(t1) */
    0xad480000,                 /* sw t0,0(t2) */
    0x25290004,                 /* addiu t1,t1,4 */
    0x152bfffc,                 /* bne t1,t3,80010024 */
    0x254a0004,                 /* addiu t2,t2,4 */
    0x3c0a8000,                 /* lui t2,0x8000 */
    0x252b0084,                 /* addiu t3,t1,132 */
    0x8d280000,                 /* lw t0,0(t1) */
    0xad480180,                 /* sw t0,384(t2) */
    0x25290004,                 /* addiu t1,t1,4 */
    0x152bfffc,                 /* bne t1,t3,80010040 */
    0x254a0004,                 /* addiu t2,t2,4 */
    0x3c108050,                 /* lui s0,0x8050 */
    0x3c1180a0,                 /* lui s1,0x80a0 */
    0x3c138020,                 /* lui s3,0x8020 */
    /* next: */
    0x8e080000,                 /* lw t0,0(s0) */
    0x8e040004,                 /* lw a0,4(s0) */
    0x8e050008,                 /* lw a1,8(s0) */
    0x8e06000c,                 /* lw a2,12(s0) */
    0x00084080,                 /* sll t0,t0,0x2 */
    0x3c098001,                 /* lui t1,0x8001 */
    0x01284821,                 /* addu t1,t1,t0 */
    0x8d290088,                 /* lw t1,136(t1) */
    0x01200008,                 /* jr t1 */
    0x26100010,                 /* addiu s0,s0,16 */
    /* the operations, by number */
    0x8001024c,
    0x800100b4,
    0x800100bc,
    0x800100c4,
    0x800100d0,
    0x800100dc,
    0x80010134,
    0x8001017c,
    0x80010190,
    0x800101a8,
    0x80010208,
    /* op_read: */
    0x10000033,                 /* b 80010184 */
    0x8c820000,                 /* lw v0,0(a0) */
    /* op_write: */
    0x1000ffe8,                 /* b 80010060 */
    0xac850000,                 /* sw a1,0(a0) */
    /* op_asid: */
    0x40845000,                 /* mtc0 a0,c0_entryhi */
    0x1000ffe5,                 /* b 80010060 */
    0x000000c0,                 /* ehb */
    /* op_pte: */
    0xac850000,                 /* sw a1,0(a0) */
    0x1000ffe2,                 /* b 80010060 */
    0xac860004,                 /* sw a2,4(a0) */
    /* op_page: */
    0x400a5000,                 /* mfc0 t2,c0_entryhi */
    0x40845000,                 /* mtc0 a0,c0_entryhi */
    0x000000c0,                 /* ehb */
    0x42000008,                 /* tlbp */
    0x000000c0,                 /* ehb */
    0x40080000,                 /* mfc0 t0,c0_index */
    0x0500000c,                 /* bltz t0,80010128 */
    0x00084b40,                 /* sll t1,t0,0xd */
    0x3c0b8000,                 /* lui t3,0x8000 */
    0x012b4825,                 /* or t1,t1,t3 */
    0x01254825,                 /* or t1,t1,a1 */
    0x308b00ff,                 /* andi t3,a0,0xff */
    0x012b4825,                 /* or t1,t1,t3 */
    0x40895000,                 /* mtc0 t1,c0_entryhi */
    0x40801000,                 /* mtc0 zero,c0_entrylo0 */
    0x40801800,                 /* mtc0 zero,c0_entrylo1 */
    0x000000c0,                 /* ehb */
    0x42000002,                 /* tlbwi */
    0x000000c0,                 /* ehb */
    0x408a5000,                 /* mtc0 t2,c0_entryhi */
    0x1000ffcc,                 /* b 80010060 */
    0x000000c0,                 /* ehb */
    /* op_all: */
    0x400a5000,                 /* mfc0 t2,c0_entryhi */
    0x40801000,                 /* mtc0 zero,c0_entrylo0 */
    0x40801800,                 /* mtc0 zero,c0_entrylo1 */
    0x3c0b8000,                 /* lui t3,0x8000 */
    0x01655825,                 /* or t3,t3,a1 */
    0x00004025,                 /* move t0,zero */
    0x00084b40,                 /* sll t1,t0,0xd */
    0x012b4825,                 /* or t1,t1,t3 */
    0x40895000,                 /* mtc0 t1,c0_entryhi */
    0x40880000,                 /* mtc0 t0,c0_index */
    0x000000c0,                 /* ehb */
    0x42000002,                 /* tlbwi */
    0x25080001,                 /* addiu t0,t0,1 */
    0x1504fff8,                 /* bne t0,a0,8001014c */
    0x000000c0,                 /* ehb */
    0x408a5000,                 /* mtc0 t2,c0_entryhi */
    0x1000ffba,                 /* b 80010060 */
    0x000000c0,                 /* ehb */
    /* op_call: */
    0x0080f809,                 /* jalr a0 */
    0x00000000,                 /* nop */
    /* log: */
    0xae220000,                 /* sw v0,0(s1) */
    0x1000ffb5,                 /* b 80010060 */
    0x26310004,                 /* addiu s1,s1,4 */
    /* op_io: */
    0x24a50001,                 /* addiu a1,a1,1 */
    0xac850000,                 /* sw a1,0(a0) */
    0x24a50001,                 /* addiu a1,a1,1 */
    0x8c820000,                 /* lw v0,0(a0) */
    0x1000fff8,                 /* b 80010184 */
    0x304200ff,                 /* andi v0,v0,0xff */
    /* op_irq: */
    0xae600000,                 /* sw zero,0(s3) */
    0x24080100,                 /* li t0,256 */
    0x40886800,                 /* mtc0 t0,c0_cause */
    0x3c091000,                 /* lui t1,0x1000 */
    0x35290101,                 /* ori t1,t1,0x101 */
    0x40896000,                 /* mtc0 t1,c0_status */
    0x000000c0,                 /* ehb */
    0x8e620000,                 /* lw v0,0(s3) */
    0x2529ffff,                 /* addiu t1,t1,-1 */
    0x40896000,                 /* mtc0 t1,c0_status */
    0x000000c0,                 /* ehb */
    0x40886800,                 /* mtc0 t0,c0_cause */
    0x000000c0,                 /* ehb */
    0x8e6a0000,                 /* lw t2,0(s3) */
    0x41606020,                 /* ei */
    0x000000c0,                 /* ehb */
    0x8e6b0000,                 /* lw t3,0(s3) */
    0x3c091000,                 /* lui t1,0x1000 */
    0x40896000,                 /* mtc0 t1,c0_status */
    0x000a5100,                 /* sll t2,t2,0x4 */
    0x000b5a00,                 /* sll t3,t3,0x8 */
    0x004a1025,                 /* or v0,v0,t2 */
    0x1000ffe0,                 /* b 80010184 */
    0x004b1025,                 /* or v0,v0,t3 */
    /* op_cu1: */
    0xae600000,                 /* sw zero,0(s3) */
    0x40846000,                 /* mtc0 a0,c0_status */
    0x000000c0,                 /* ehb */
    0x24025678,                 /* li v0,22136 */
    0x50400005,                 /* beqzl v0,80010230 */
    0x00000000,                 /* nop */
    0x44850000,                 /* mtc1 a1,$f0 */
    0x44020000,                 /* mfc1 v0,$f0 */
    0x10000001,                 /* b 80010230 */
    0x44800000,                 /* mtc1 zero,$f0 */
    0x3c091000,                 /* lui t1,0x1000 */
    0x40896000,                 /* mtc0 t1,c0_status */
    0x000000c0,                 /* ehb */
    0x8e6a0000,                 /* lw t2,0(s3) */
    0x000a5400,                 /* sll t2,t2,0x10 */
    0x1000ffcf,                 /* b 80010184 */
    0x004a1025,                 /* or v0,v0,t2 */
    /* op_end: */
    0x2408600d,                 /* li t0,24589 */
    0xae681000,                 /* sw t0,4096(s3) */
    0x1000ffff,                 /* b 80010254 */
    0x00000000,                 /* nop */
    /* refill: */
    0x401a5000,                 /* mfc0 k0,c0_entryhi */
    0x335a00ff,                 /* andi k0,k0,0xff */
    0x001ad300,                 /* sll k0,k0,0xc */
    0x3c1b803f,                 /* lui k1,0x803f */
    0x377bf000,                 /* ori k1,k1,0xf000 */
    0x037ad821,                 /* addu k1,k1,k0 */
    0x401a4000,                 /* mfc0 k0,c0_badvaddr */
    0x001ad342,                 /* srl k0,k0,0xd */
    0x001ad0c0,                 /* sll k0,k0,0x3 */
    0x037ad821,                 /* addu k1,k1,k0 */
    0x8f7a0000,                 /* lw k0,0(k1) */
    0x8f7b0004,                 /* lw k1,4(k1) */
    0x409a1000,                 /* mtc0 k0,c0_entrylo0 */
    0x409b1800,                 /* mtc0 k1,c0_entrylo1 */
    0x000000c0,                 /* ehb */
    0x42000006,                 /* tlbwr */
    0x42000018,                 /* eret */
    /* general: */
    0x401a6800,                 /* mfc0 k0,c0_cause */
    0x335a007c,                 /* andi k0,k0,0x7c */
    0x1340000e,                 /* beqz k0,800102e4 */
    0x3c1b8020,                 /* lui k1,0x8020 */
    0x275affd4,                 /* addiu k0,k0,-44 */
    0x17400011,                 /* bnez k0,800102fc */
    0x8f7a0000,                 /* lw k0,0(k1) */
    0x275a0001,                 /* addiu k0,k0,1 */
    0xaf7a0000,                 /* sw k0,0(k1) */
    0x401b6800,                 /* mfc0 k1,c0_cause */
    0x401a7000,                 /* mfc0 k0,c0_epc */
    0x07610002,                 /* bgez k1,800102d8 */
    0x275a0004,                 /* addiu k0,k0,4 */
    0x275a0004,                 /* addiu k0,k0,4 */
    0x409a7000,                 /* mtc0 k0,c0_epc */
    0x000000c0,                 /* ehb */
    0x42000018,                 /* eret */
    0x8f7a0000,                 /* lw k0,0(k1) */
    0x275a0001,                 /* addiu k0,k0,1 */
    0xaf7a0000,                 /* sw k0,0(k1) */
    0x40806800,                 /* mtc0 zero,c0_cause */
    0x000000c0,                 /* ehb */
    0x42000018,                 /* eret */
    0x401a6800,                 /* mfc0 k0,c0_cause */
    0xaf7a0004,                 /* sw k0,4(k1) */
    0x401a7000,                 /* mfc0 k0,c0_epc */
    0xaf7a0008,                 /* sw k0,8(k1) */
    0x401a4000,                 /* mfc0 k0,c0_badvaddr */
    0xaf7a000c,                 /* sw k0,12(k1) */
    0x241a0bad,                 /* li k0,2989 */
    0xaf7a1000,                 /* sw k0,4096(k1) */
    0x1000ffff,                 /* b 8001031c */
    0x00000000,                 /* nop */
    /* end: */
};

typedef struct {
    const char *machine;
    const char *args;
    unsigned entries;           /* of the VTLB and the FTLB */
    uint32_t inval;             /* what else a flush sets in EntryHi */
} Part;

typedef struct {
    GArray *ops, *log;
    uint32_t data[NR_PAGES];    /* the word at 0 and what CODE returns */
    uint32_t code[NR_PAGES];
    uint16_t map[NR_ASIDS][NR_PAIRS][2];
} Model;

static void op(Model *m, uint32_t nr, uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t w[4] = {
        cpu_to_le32(nr), cpu_to_le32(a), cpu_to_le32(b), cpu_to_le32(c),
    };

    g_array_append_vals(m->ops, w, 4);
}

static void log_word(Model *m, uint32_t v)
{
    v = cpu_to_le32(v);
    g_array_append_val(m->log, v);
}

static void op_pte(Model *m, int asid, int pair)
{
    uint32_t lo[2];

    for (int i = 0; i < 2; i++) {
        lo[i] = ((PAGES >> 12) + m->map[asid][pair][i]) << 6 | 3 << 3 |
                1 << 2 | 1 << 1 | (pair >= NR_PAIRS - NR_GLOBAL);
    }
    op(m, OP_PTE, 0x80000000 + TABLES + asid * 0x1000 + pair * 8,
       lo[0], lo[1]);
}

/* Map @pair of @asid, or of all for a global one, to two other pages */
static void remap(Model *m, GRand *r, int asid, int pair)
{
    uint16_t p[2] = {
        g_rand_int_range(r, 0, NR_PAGES), g_rand_int_range(r, 0, NR_PAGES),
    };
    bool global = pair >= NR_PAIRS - NR_GLOBAL;

    for (int a = global ? 0 : asid; a < (global ? NR_ASIDS : asid + 1); a++) {
        memcpy(m->map[a][pair], p, sizeof(p));
        op_pte(m, a, pair);
    }
}

static void op_read(Model *m, int pair)
{
    op(m, OP_READ, VA + pair * 0x2000, 0, 0);
    log_word(m, m->data[m->map[0][pair][0]]);
}

/*
 * In a TLB just flushed, flush one page, let the refills go once round the
 * other entries and on to the first ones, then flush all of it: that writes
 * what is there already to the entry the first flush left, and the entries
 * the refills replaced must go, too.
 */
static void flush_twice(Model *m, const Part *part, GRand *r)
{
    op(m, OP_ALL, part->entries, part->inval, 0);
    for (int p = 0; p < 10; p++) {
        op_read(m, p);
    }
    remap(m, r, 0, 8);
    op(m, OP_PAGE, VA + 8 * 0x2000, part->inval, 0);
    for (int p = 10; p < 10 + 32 - 10 + 4; p++) {
        op_read(m, p);
    }
    for (int p = 0; p < 4; p++) {
        remap(m, r, 0, p);
    }
    op(m, OP_ALL, part->entries, part->inval, 0);
    for (int p = 0; p < 4; p++) {
        op_read(m, p);
    }
}

static void model_run(Model *m, const Part *part, GRand *r)
{
    int asid = 0, span = NR_PAIRS;

    for (int a = 0; a < NR_ASIDS; a++) {
        for (int p = 0; p < NR_PAIRS - (a ? NR_GLOBAL : 0); p++) {
            remap(m, r, a, p);
        }
    }
    op(m, OP_ALL, part->entries, part->inval, 0);
    op(m, OP_ASID, 0, 0, 0);
    flush_twice(m, part, r);

    for (int i = 0; i < NR_OPS; i++) {
        int n = g_rand_int_range(r, 0, 1000);
        int pair;

        /* few pages at times, so that a flush finds entries of the last one */
        if (i % 1000 == 0) {
            span = NR_PAIRS >> g_rand_int_range(r, 0, 6);
        }
        /* some pages more often than others */
        pair = g_rand_int_range(r, 0, span) >> (g_rand_boolean(r) ? 3 : 0);
        int half = g_rand_int_range(r, 0, 2);
        int page = m->map[asid][pair][half];
        uint32_t va = VA + pair * 0x2000 + half * 0x1000;
        uint32_t v = g_rand_int(r) & 0xffff;

        if (n < 350) {
            op(m, OP_READ, va, 0, 0);
            log_word(m, m->data[page]);
        } else if (n < 550) {
            op(m, OP_WRITE, va, v, 0);
            m->data[page] = v;
        } else if (n < 800) {
            op(m, OP_CALL, va + CODE, 0, 0);
            log_word(m, m->code[page]);
        } else if (n < 880) {
            op(m, OP_WRITE, va + CODE + 4, 0x34020000 | v, 0);
            m->code[page] = v;
        } else if (n < 930) {
            asid = g_rand_int_range(r, 0, NR_ASIDS);
            op(m, OP_ASID, asid, 0, 0);
        } else if (n < 970) {
            /* a page of the current ASID or of another */
            int a = g_rand_boolean(r) ? asid : g_rand_int_range(r, 0, NR_ASIDS);

            remap(m, r, a, pair);
            op(m, OP_PAGE, (va & ~0x1fff) | a, part->inval, 0);
        } else if (n < 972 || (span < NR_PAIRS && n < 985)) {
            for (int k = 0; k < 64; k++) {
                remap(m, r, g_rand_int_range(r, 0, NR_ASIDS),
                      g_rand_int_range(r, 0, span));
            }
            op(m, OP_ALL, part->entries, part->inval, 0);
        } else if (n < 990) {
            op(m, OP_IO, TCU_TDFR0, v, 0);
            log_word(m, (v + 1) & 0xff);
        } else if (n < 995) {
            op(m, OP_IRQ, 0, 0, 0);
            log_word(m, 0x211);
        } else {
            bool on = g_rand_boolean(r);

            op(m, OP_CU1, on ? 0x30000000 : 0x10000000, v, 0);
            log_word(m, on ? v : 0x35678);
        }
    }
    op(m, OP_END, 0, 0, 0);
    g_assert_cmpuint(m->ops->len * 4, <=, LOG - OPS);
}

static char *image(void)
{
    g_autofree uint8_t *img = g_malloc0(64 + sizeof(prog));
    char *path;
    int fd = g_file_open_tmp("ingenic-tlb-prog-XXXXXX", &path, NULL);

    for (int i = 0; i < ARRAY_SIZE(prog); i++) {
        stl_le_p(img + 64 + 4 * i, prog[i]);
    }
    stl_be_p(img, 0x27051956);
    stl_be_p(img + 12, sizeof(prog));
    stl_be_p(img + 16, PROG_LOAD);
    stl_be_p(img + 20, PROG_LOAD);
    img[28] = 5;                        /* Linux */
    img[29] = 5;                        /* MIPS */
    img[30] = 2;                        /* kernel */
    g_assert(write(fd, img, 64 + sizeof(prog)) == 64 + sizeof(prog));
    close(fd);
    return path;
}

static void test_tlb(const void *data)
{
    const Part *p = data;
    g_autofree char *img = image();
    g_autofree Model *m = g_new0(Model, 1);
    g_autofree uint32_t *got = NULL;
    g_autoptr(GRand) r = g_rand_new_with_seed(g_test_rand_int());
    QTestState *qts = qtest_initf("-machine %s -m 128 -kernel %s -accel tcg"
                                  " -S %s", p->machine, img, p->args);

    m->ops = g_array_new(false, false, 4);
    m->log = g_array_new(false, false, 4);
    for (int i = 0; i < NR_PAGES; i++) {
        uint32_t a = PAGES + i * 4096;

        m->data[i] = 0x10000 + i;
        m->code[i] = i;
        qtest_writel(qts, a, m->data[i]);
        qtest_writel(qts, a + CODE, 0x03e00008);
        qtest_writel(qts, a + CODE + 4, 0x34020000 | i);
    }
    model_run(m, p, r);
    qtest_bufwrite(qts, OPS, m->ops->data, m->ops->len * 4);
    qtest_qmp_assert_success(qts, "{ 'execute': 'cont' }");

    for (int i = 0; i < 6000 && !qtest_readl(qts, PROG_DONE); i++) {
        g_usleep(10 * 1000);
    }
    if (qtest_readl(qts, PROG_DONE) != 0x600d) {
        g_test_message("Cause 0x%08x EPC 0x%08x BadVAddr 0x%08x",
                       qtest_readl(qts, PROG_ERR),
                       qtest_readl(qts, PROG_ERR + 4),
                       qtest_readl(qts, PROG_ERR + 8));
    }
    g_assert_cmphex(qtest_readl(qts, PROG_DONE), ==, 0x600d);

    got = g_new(uint32_t, m->log->len);
    qtest_bufread(qts, LOG, got, m->log->len * 4);
    for (int i = 0; i < m->log->len; i++) {
        if (got[i] != g_array_index(m->log, uint32_t, i)) {
            g_test_message("read %d of %u", i, m->log->len);
        }
        g_assert_cmphex(le32_to_cpu(got[i]), ==,
                        le32_to_cpu(g_array_index(m->log, uint32_t, i)));
    }
    qtest_quit(qts);
    g_array_free(m->ops, true);
    g_array_free(m->log, true);
    unlink(img);
}

int main(int argc, char **argv)
{
    static const Part t31 = { "ingenic-t31", "", 32, 0 };
    static const Part t31_plain = {
        "ingenic-t31", "-global mips-cpu.tlb-shadow=off", 32, 0,
    };
    /* a VTLB of 32 and an FTLB of 256; EHINV flushes an entry */
    static const Part t40 = { "ingenic-t40", "", 32 + 256, 1 << 10 };

    g_test_init(&argc, &argv, NULL);
    qtest_add_data_func("ingenic-tlb/t31", &t31, test_tlb);
    qtest_add_data_func("ingenic-tlb/t31-no-shadow", &t31_plain, test_tlb);
    qtest_add_data_func("ingenic-tlb/t40", &t40, test_tlb);
    return g_test_run();
}
