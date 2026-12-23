/*
 * ingenic-tlb-fuzz-test's program for one core: see the test. It keeps what
 * each page holds and what each address space maps, and stops with the state
 * 0xbad and what was wrong in RESULT when the TLB gives anything else. With
 * F_UART it reports on UART1, for runs without the test:
 *
 *   -kernel tlb.img -device loader,addr=0x300000,data=SEED,data-len=4
 *   -device loader,addr=0x30000c,data=2,data-len=4
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
typedef unsigned long long u64;
#define UART 0xb0031000
/* what the test sets before the start, 0 for the default, and what it reads */
#define PARAM  ((volatile u32 *)0x80300000)
#define RESULT ((volatile u32 *)0x80300040)
enum { P_SEED, P_NTLB, P_INV, P_FLAGS, P_OPS, P_ASIDS };
enum { F_TIMER = 1, F_UART = 2 };
static u32 NTLB, EHI_INV, timer, uart, max_ops;
#define mfc0(r, s)                                                            \
    ({                                                                        \
        u32 v;                                                                \
        asm volatile("mfc0 %0,$" #r "," #s : "=r"(v));                        \
        v;                                                                    \
    })
#define mtc0(v, r, s)                                                         \
    asm volatile("mtc0 %z0,$" #r "," #s "; ehb" :: "Jr"((u32)(v)))
#define R32(a) (*(volatile u32 *)(a))
extern char refill_vec[], refill_end[], gen_vec[], gen_end[];
u32 a_rd(u32), a_wr(u32, u32), a_call(u32), a_user(u32, u32);
volatile u32 g_fault[8], g_irq[8];

static void pc(int c)
{
    if (!uart) {
        return;
    }
    while (!(R32(UART + 0x14) & 0x20)) {
    }
    R32(UART) = c;
}

static void ps(const char *s)
{
    while (*s) {
        if (*s == '\n') {
            pc('\r');
        }
        pc(*s++);
    }
}

static void px(u32 v)
{
    for (int i = 28; i >= 0; i -= 4) {
        pc("0123456789abcdef"[v >> i & 15]);
    }
    pc(' ');
}

static void stop(u32 state)
{
    ps("END\n");
    RESULT[0] = state;
    for (;;) {
    }
}

void fatal(void)
{
    ps("FATAL cause/bad/epc ");
    px(g_fault[4]);
    px(g_fault[1]);
    px(g_fault[2]);
    RESULT[1] = (u32)"fatal";
    for (int i = 0; i < 5; i++) {
        RESULT[2 + i] = g_fault[i];
    }
    stop(0xbad);
}

static u32 rs;

static u32 rnd(void)
{
    rs ^= rs << 13;
    rs ^= rs >> 17;
    rs ^= rs << 5;
    return rs;
}

static u32 rn(u32 n)
{
    return (u32)(((u64)rnd() * n) >> 32);
}

/* memory */
#define NP    2048
#define PG(p) (0x81000000u + (p) * 4096)
#define NMM   24
#define NPAIR 256
static u16 tag[NP], ctag[NP];
/* the model: mm -> page and flags; the hardware asid of each mm */
struct pte {
    u16 p;
    u8 v, d;
};
static struct pte m_u[NMM][NPAIR * 2], m_k[NPAIR * 2], m_l[NMM][64];
static u32 asid_of[NMM], next_asid, asid_max = 256, cur, wired;
static u32 pairs = 256, ops, nflush, nfault;
#define PT(a)  ((volatile u32 *)(0x80400000u + ((a) << 14)))
#define PTL(a) ((volatile u32 *)(0x80900000u + ((a) << 8)))
#define PTK    ((volatile u32 *)0x80a00000u)

static u32 lo(struct pte e, int g)
{
    return ((0x1000 + e.p) << 6) | 3 << 3 | e.d << 2 | e.v << 1 | g;
}

#define VA(i)  (0x00400000u + (i) * 4096) /* pair index 512.. */
#define KVA(i) (0xc0000000u + (i) * 4096)
#define LVA(i) (0x10000000u + (i) * 65536)

static void put_u(int mm, int i)
{
    PT(asid_of[mm])[((VA(i) >> 13 & 0x7ff) * 2) + (i & 1)] = lo(m_u[mm][i], 0);
}

static void put_k(int i)
{
    PTK[i] = lo(m_k[i], 1);
}

static void put_l(int mm, int i)
{
    PTL(asid_of[mm])[i] = lo(m_l[mm][i], 0);
}

static u32 ehi(void)
{
    return asid_of[cur];
}

#define tlbop(x) asm volatile("ehb; " #x "; ehb" ::: "memory")

static void flush_all(void)
{
    u32 old = mfc0(10, 0);
    nflush++;
    mtc0(0, 2, 0);
    mtc0(0, 3, 0);
    for (u32 i = wired; i < NTLB; i++) {
        mtc0(0x80000000u + (i << 13) + EHI_INV, 10, 0);
        mtc0(i, 0, 0);
        tlbop(tlbwi);
    }
    mtc0(old, 10, 0);
}

static void flush_page(u32 va, u32 a)
{
    u32 old = mfc0(10, 0);
    int idx;
    mtc0((va & ~0x1fff) | a, 10, 0);
    tlbop(tlbp);
    idx = mfc0(0, 0);
    mtc0(0, 2, 0);
    mtc0(0, 3, 0);
    if (idx >= 0) {
        mtc0(0x80000000u + (idx << 13) + EHI_INV, 10, 0);
        tlbop(tlbwi);
    }
    mtc0(old, 10, 0);
}

/* A PTE made more permissive, as Linux does it: TLBP, then TLBWI or TLBWR */
static void update_entry(u32 va, u32 a, u32 l0, u32 l1)
{
    u32 old = mfc0(10, 0);
    mtc0((va & ~0x1fff) | a, 10, 0);
    tlbop(tlbp);
    mtc0(l0, 2, 0);
    mtc0(l1, 3, 0);
    if ((int)mfc0(0, 0) >= 0) {
        tlbop(tlbwi);
    } else {
        tlbop(tlbwr);
    }
    mtc0(old, 10, 0);
}

static void get_asid(int mm)
{
    if (next_asid >= asid_max) {
        /* wrap: all get new ones, the TLB goes */
        flush_all();
        next_asid = 0;
        asid_max = PARAM[P_ASIDS] ?: rnd() & 3 ? 4 + rn(60) : 256;
        for (int i = 0; i < NMM; i++) {
            asid_of[i] = ~0u;
        }
    }
    asid_of[mm] = next_asid++;
    for (int i = 0; i < NPAIR * 2; i++) {
        put_u(mm, i);
    }
    for (int i = 0; i < 64; i++) {
        put_l(mm, i);
    }
}

static struct pte rpte(void)
{
    u32 f = rn(16);
    return (struct pte){rn(NP), f != 0, f > 2};
}

static struct pte lpte(void)
{
    u32 f = rn(16);
    return (struct pte){rn(NP / 16) * 16, f != 0, f > 2};
}

static void bad(const char *what, u32 va, u32 got, u32 want)
{
    ps("BAD ");
    ps(what);
    ps(" va/got/want/fault/asid/op/flushes ");
    px(va);
    px(got);
    px(want);
    px(g_fault[0]);
    px(ehi());
    px(ops);
    px(nflush);
    ps("\n");
    RESULT[1] = (u32)what;
    RESULT[2] = va;
    RESULT[3] = got;
    RESULT[4] = want;
    RESULT[5] = g_fault[0];
    RESULT[6] = ehi();
    RESULT[7] = ops;
    RESULT[8] = nflush;
    stop(0xbad);
}

static u32 slot(void)
{
    u32 n = pairs * 2;
    return rnd() & 1 ? rn(n) : rn(n / 8 + 1);
}

static void access(u32 va, struct pte e, int large, u32 sub, struct pte nx,
                   int has_next)
{
    u32 p = e.p + sub, k = rn(100), v;
    if (k < 40) {
        v = a_rd(va);
        if (e.v ? v != (0x34030000u | tag[p]) || g_fault[0]
                : g_fault[0] != 2 << 2) {
            bad("read", va, v, 0x34030000u | tag[p]);
        }
    } else if (k < 60) {
        u32 t = rnd() & 0xffff;
        a_wr(va, 0x34030000u | t);
        if (!e.v   ? g_fault[0] != 3 << 2
            : !e.d ? g_fault[0] != 1 << 2
                   : g_fault[0] != 0) {
            bad("write", va, 0, e.v | e.d << 1);
        }
        if (e.v && e.d) {
            tag[p] = t;
        }
        if (R32(PG(p)) != (0x34030000u | tag[p])) {
            bad("written", va, R32(PG(p)), tag[p]);
        }
    } else if (k < 72) {
        v = a_call(va + 0x800);
        if (e.v ? v != ctag[p] || g_fault[0] : g_fault[0] != 2 << 2) {
            bad("call", va, v, ctag[p]);
        }
    } else if (k < 76 && e.v) {
        u32 t = rnd() & 0x7fff;
        /* change the code, by the mapping or by KSEG0 */
        if (e.d && k & 1) {
            a_wr(va + 0x804, 0x34020000u | t);
        } else {
            R32(PG(p) + 0x804) = 0x34020000u | t;
        }
        ctag[p] = t;
        v = a_call(va + 0x800);
        if (v != t) {
            bad("new code", va, v, t);
        }
    } else if (k < 86 && has_next) {
        v = a_call(va + 0xff8);
        if (!e.v || !nx.v) {
            if (g_fault[0] != 2 << 2) {
                bad("cross fault", va, v, 0);
            }
        } else if (v != ((p & 0x7fff) | (u32)tag[nx.p + (large ? sub + 1 : 0)]
                                            << 16) ||
                   g_fault[0]) {
            bad("cross", va, v, (p & 0x7fff) | (u32)tag[nx.p] << 16);
        }
    } else if (va < 0x80000000u) {
        v = a_user(va + 0x900, va);
        if (e.v ? v != (0x34030000u | tag[p]) || g_fault[0]
                : g_fault[0] != 2 << 2) {
            bad("user", va, v, 0x34030000u | tag[p]);
        }
    } else {
        /* user mode may not go there */
        struct pte *c = &m_u[cur][0];
        v = a_user(VA(0) + 0x900, va);
        if (g_fault[0] != (c->v ? 4 << 2 : 2 << 2)) {
            bad("user kseg2", va, v, 4 << 2);
        }
    }
    if (g_fault[0]) {
        nfault++;
    }
}

static void switch_mm(void)
{
    cur = rn(NMM);
    if (asid_of[cur] == ~0u || rn(50) == 0) {
        get_asid(cur);
    }
    mtc0(ehi(), 10, 0);
}

static u32 last_irq, last_t;

static void irq_check(void)
{
    if (!timer) {
        return;
    }
    u32 now = mfc0(9, 0);
    if (g_irq[0] != last_irq) {
        last_irq = g_irq[0];
        last_t = now;
    } else if (now - last_t > 2400000000u) {
        ps("BAD lost timer interrupt: cause/status/compare ");
        px(mfc0(13, 0));
        px(mfc0(12, 0));
        px(mfc0(11, 0));
        ps("\n");
        bad("lost timer interrupt", 0, mfc0(13, 0), mfc0(12, 0));
    }
}

void main(void)
{
    u32 rounds = 0, ph = 0;

    rs = PARAM[P_SEED] * 2654435761u + 12345;
    NTLB = PARAM[P_NTLB] ?: 32;
    EHI_INV = PARAM[P_INV];
    max_ops = PARAM[P_OPS];
    timer = PARAM[P_FLAGS] & F_TIMER;
    uart = PARAM[P_FLAGS] & F_UART;
    R32(UART + 0x0c) = 0x83;
    R32(UART) = 13;
    R32(UART + 4) = 0;
    R32(UART + 0x0c) = 3;
    R32(UART + 8) = 0x11;
    for (u32 *d = (u32 *)0x80000000u, *f = (u32 *)refill_vec;
         f < (u32 *)refill_end;) {
        *d++ = *f++;
    }
    for (u32 *d = (u32 *)0x80000180u, *f = (u32 *)gen_vec;
         f < (u32 *)gen_end;) {
        *d++ = *f++;
    }
    asm volatile("sync; synci 0($0); ehb");
    mtc0(0, 5, 0);
    mtc0(0, 6, 0);
    mtc0(0x10000000, 12, 0);
    for (int p = 0; p < NP; p++) {
        tag[p] = rnd();
        ctag[p] = rnd() & 0x7fff;
        R32(PG(p)) = 0x34030000u | tag[p]; /* ori v1,zero,tag */
        R32(PG(p) + 4) = 0x03e00008;
        R32(PG(p) + 8) = 0;
        R32(PG(p) + 0x800) = 0x03e00008;
        R32(PG(p) + 0x804) = 0x34020000u | ctag[p];
        R32(PG(p) + 0x900) = 0x8c820000;
        R32(PG(p) + 0x904) = 0x0000000c;
        R32(PG(p) + 0xff8) = 0;
        R32(PG(p) + 0xffc) = 0x34020000u | (p & 0x7fff);
    }
    for (int m = 0; m < NMM; m++) {
        asid_of[m] = ~0u;
        for (int i = 0; i < NPAIR * 2; i++) {
            m_u[m][i] = rpte();
        }
        for (int i = 0; i < 64; i++) {
            m_l[m][i] = lpte();
        }
    }
    for (int i = 0; i < NPAIR * 2; i++) {
        m_k[i] = rpte();
        put_k(i);
    }
    flush_all();
    get_asid(0);
    cur = 0;
    mtc0(ehi(), 10, 0);
    if (timer) {
        g_irq[1] = 20000;
        mtc0(mfc0(9, 0) + 20000000, 11, 0);
        mtc0(0x10008301, 12, 0);
    }
    last_t = mfc0(9, 0);
    ps("start\n");
    for (;;) {
        /* the working set and how often what is done, by phase */
        if (!(ops % 20000)) {
            u32 r = rn(6);
            pairs = r == 0   ? 4
                    : r == 1 ? 12
                    : r == 2 ? 20
                    : r == 3 ? 40
                    : r == 4 ? 100
                             : NPAIR;
            ph = rn(4);
            if (!(++rounds % 5)) {
                ps("ok ");
                px(rounds);
                px(ops);
                px(nflush);
                px(nfault);
                px(g_irq[0]);
                ps("\n");
            }
        }
        RESULT[12] = ++ops;
        if (ops == max_ops) {
            stop(0x600d);
        }
        u32 k = rn(1000), i = slot(), t = rn(10);
        u32 pchg = ph == 0   ? 20
                   : ph == 1 ? 200
                             : 60,
            pall = ph == 2 ? 40 : 4, psw = ph == 3 ? 200 : 30;
        irq_check();
        if (k < pchg) {
            u32 w = rn(10);
            if (w < 5) { /* one user page, of this mm or another */
                int mm = rnd() & 1 ? cur : rn(NMM);
                m_u[mm][i] = rpte();
                if (asid_of[mm] != ~0u) {
                    put_u(mm, i);
                    flush_page(VA(i), asid_of[mm]);
                }
            } else if (w < 7) { /* one of the kernel's */
                m_k[i] = rpte();
                put_k(i);
                flush_page(KVA(i), ehi());
            } else if (w < 8) {
                int mm = rnd() & 1 ? cur : rn(NMM);
                u32 l = i & 63;
                m_l[mm][l] = lpte();
                if (asid_of[mm] != ~0u) {
                    put_l(mm, l);
                    flush_page(LVA(l), asid_of[mm]);
                }
            } else { /* more permissive: update in place */
                struct pte *e = &m_u[cur][i];
                e->v = 1;
                e->d = rnd() & 1 ? 1 : e->d;
                put_u(cur, i);
                update_entry(VA(i), ehi(), lo(m_u[cur][i & ~1], 0),
                             lo(m_u[cur][i | 1], 0));
            }
        } else if (k < pchg + pall) { /* many at once, then all go */
            u32 n = rn(40), w = rnd() & 3;
            for (u32 j = 0; j < n; j++) {
                i = slot();
                if (w) {
                    m_k[i] = rpte();
                    put_k(i);
                } else {
                    m_u[cur][i] = rpte();
                    put_u(cur, i);
                }
            }
            if (w == 0 && rnd() & 1) {
                get_asid(cur);
                mtc0(ehi(), 10, 0);
            } else {
                flush_all();
            }
        } else if (k < pchg + pall + psw) {
            switch_mm();
        } else if (k <
                   pchg + pall + psw + 3) { /* a TLBR, as debug code does */
            u32 o = mfc0(10, 0);
            mtc0(rn(NTLB), 0, 0);
            tlbop(tlbr);
            mtc0(0, 5, 0);
            mtc0(o, 10, 0);
        } else if (k < pchg + pall + psw + 5) { /* wired entries come and go */
            if (wired) {
                wired = 0;
                mtc0(0, 6, 0);
                flush_all();
            } else {
                flush_all();
                wired = 1 + rn(4);
                mtc0(wired, 6, 0);
            }
        } else if (timer &&
                   k < pchg + pall + psw + 8) { /* a software interrupt */
            u32 b = g_irq[2];
            mtc0(0x100, 13, 0);
            if (g_irq[2] != b + 1) {
                bad("soft irq", 0, g_irq[2], b + 1);
            }
            mtc0(0x10008300, 12, 0);
            mtc0(0x200, 13, 0);
            if (g_irq[2] != b + 1) {
                bad("soft irq while off", 0, g_irq[2], b + 1);
            }
            if (rnd() & 1) {
                asm volatile("ei; ehb");
            } else {
                mtc0(0x10008301, 12, 0);
            }
            if (g_irq[2] != b + 2) {
                bad("soft irq let in", 0, g_irq[2], b + 2);
            }
        } else if (timer && k < pchg + pall + psw + 9) {
            /* Count stands in WAIT, so something else has to end it */
            mtc0(0x10008300, 12, 0);
            mtc0(0x100, 13, 0);
            asm volatile("wait");
            u32 b = g_irq[2];
            asm volatile("ei; ehb");
            if (g_irq[2] != b + 1) {
                bad("soft irq in wait", 0, g_irq[2], b + 1);
            }
        } else if (t < 7) {
            access(VA(i), m_u[cur][i], 0, 0, m_u[cur][(i + 1) % (NPAIR * 2)],
                   i + 1 < NPAIR * 2);
        } else if (t < 9) {
            access(KVA(i), m_k[i], 0, 0, m_k[(i + 1) % (NPAIR * 2)],
                   i + 1 < NPAIR * 2);
        } else {
            u32 l = i & 63, sub = rn(16);
            access(LVA(l) + sub * 4096, m_l[cur][l], 1, sub, m_l[cur][l],
                   sub < 15);
        }
    }
}
