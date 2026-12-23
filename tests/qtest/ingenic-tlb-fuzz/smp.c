/*
 * ingenic-tlb-fuzz-test's program for two cores: see the test. A read of a
 * kernel page counts only if the page's version stood still around it. P_INV
 * leaves out the software interrupts and WAIT.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
typedef unsigned long long u64;
#define PARAM  ((volatile u32 *)0x80300000)
#define RESULT ((volatile u32 *)0x80300040)
enum { P_SEED, P_NTLB, P_INV, P_FLAGS, P_OPS };
enum { F_UART = 2 };
static u32 uart;
#define NTLB  288
#define UART  0xb0031000
#define CCU   0xb2200000
#define GOST  0xb2000000
#define mfc0(r, s)                                                            \
    ({                                                                        \
        u32 v;                                                                \
        asm volatile("mfc0 %0,$" #r "," #s : "=r"(v));                        \
        v;                                                                    \
    })
#define mtc0(v, r, s)                                                         \
    asm volatile("mtc0 %z0,$" #r "," #s "; ehb" :: "Jr"((u32)(v)))
#define R32(a) (*(volatile u32 *)(a))
#define MB()   asm volatile("sync" ::: "memory")
extern char refill_vec[], refill_end[], gen_vec[], gen_end[], start1[];
u32 a_rd(u32, u32 *);
static volatile u32 dead;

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
    dead = 1;
    ps("END\n");
    RESULT[0] = state;
    for (;;) {
    }
}

#define NOTE(w, a, b, c)                                                      \
    (RESULT[1] = (u32)(w), RESULT[2] = (a), RESULT[3] = (b), RESULT[4] = (c))
#define CPU() (mfc0(15, 1) & 1)

void fatal(void)
{
    u32 a = mfc0(13, 0), b = mfc0(8, 0), c = mfc0(14, 0);
    ps("FATAL cpu/cause/bad/epc ");
    px(CPU());
    px(a);
    px(b);
    px(c);
    NOTE("fatal", b, a, c);
    stop(0xbad);
}

static u32 rs[2];

static u32 rnd(void)
{
    u32 *r = &rs[CPU()];
    *r ^= *r << 13;
    *r ^= *r >> 17;
    *r ^= *r << 5;
    return *r;
}

static u32 rn(u32 n)
{
    return (u32)(((u64)rnd() * n) >> 32);
}

#define NP       1024
#define PG(p)    (0x81000000u + (p) * 4096)
#define NK       128
#define NU       128
#define KVA(i)   (0xc0000000u + (i) * 4096)
#define VA(i)    (0x00400000u + (i) * 4096)
#define PTK      ((volatile u32 *)0x80a00000u)
#define PT(c, a) ((volatile u32 *)(0x80400000u + ((c) << 21) + ((a) << 14)))
#define NA       20
/* the kernel's pages: version, odd while they change, and what they are */
static volatile u32 ver[NK], kp[NK];
static u16 up[2][NA][NU];
/* a request to flush a kernel page, and its count of answers */
static volatile struct {
    u32 what, seq, pad[14];
} req[2];
static volatile struct {
    u32 ack, irqs, soft, pad[13];
} st[2];
#define tlbop(x) asm volatile("ehb; " #x "; ehb" ::: "memory")

static u32 now(void)
{
    return R32(GOST + 0x10);
}

static void flush_page(u32 va, u32 a)
{
    u32 old = mfc0(10, 0);
    mtc0((va & ~0x1fff) | a, 10, 0);
    tlbop(tlbp);
    int idx = mfc0(0, 0);
    mtc0(0, 2, 0);
    mtc0(0, 3, 0);
    if (idx >= 0) {
        mtc0(0x80000000u + (idx << 13) + 0x400, 10, 0);
        tlbop(tlbwi);
    }
    mtc0(old, 10, 0);
}

static void flush_all(void)
{
    u32 old = mfc0(10, 0);
    if (rnd() & 1) {
        mtc0(0, 0, 0);
        tlbop(.word 0x42000004);
    } else {
        mtc0(0, 2, 0);
        mtc0(0, 3, 0);
        for (u32 i = 0; i < NTLB; i++) {
            mtc0(0x80000000u + (i << 13) + 0x400, 10, 0);
            mtc0(i, 0, 0);
            tlbop(tlbwi);
        }
    }
    mtc0(old, 10, 0);
}

void irq(void)
{
    u32 c = CPU(), cause = mfc0(13, 0) & mfc0(12, 0);
    st[c].irqs++;
    if (cause & 0x300) {
        st[c].soft++;
        mtc0(0, 13, 0);
    }
    if (cause & 0x800) {
        R32(CCU + 0x1000 + 4 * c) = 0;
        (void)R32(CCU + 0x1000 + 4 * c);
        MB();
        u32 s = req[c].seq, w = req[c].what;
        if (s != st[c].ack) {
            if (w == ~0u) {
                flush_all();
            } else {
                flush_page(KVA(w), mfc0(10, 0) & 0xff);
            }
            MB();
            st[c].ack = s;
            MB();
        }
    }
}

static u32 irq_off(void)
{
    u32 v;
    asm volatile("di %0; ehb" : "=r"(v));
    return v;
}

static void irq_on(u32 how)
{
    if (how == 0) {
        asm volatile("ei; ehb");
    } else if (how == 1) {
        mtc0(0x10000b01, 12, 0);
    } else {
        u32 t;
        asm volatile(
            ".set push; .set noreorder; .set noat; la %0,1f; mtc0 %0,$14; "
            "mfc0 %0,$12; ori %0,%0,3; mtc0 %0,$12; ehb; eret; 1: .set pop"
            : "=&r"(t)::"memory");
    }
}

static volatile u32 lock;

static int trylock(void)
{
    u32 o, n;
    asm volatile(
        "1: ll %0,%2; bnez %0,2f; li %1,1; sc %1,%2; beqz %1,1b; sync; 2:"
        : "=&r"(o), "=&r"(n), "+m"(lock)::"memory");
    return !o;
}

static void shoot(u32 c, u32 w)
{
    u32 o = !c, t0, s;
    /* interrupts are on: the other core may ask, too */
    req[o].what = w;
    MB();
    s = req[o].seq + 1;
    req[o].seq = s;
    MB();
    R32(CCU + 0x1000 + 4 * o) = 1;
    t0 = now();
    while (st[o].ack != s) {
        if (dead) {
            for (;;) {
            }
        }
        if (now() - t0 > 24000000u * 20) {
            ps("BAD IPI lost: cpu/ack/seq/mipr/mimr/gimr ");
            px(c);
            px(st[o].ack);
            px(s);
            px(R32(CCU + 0x140));
            px(R32(CCU + 0x160));
            px(R32(CCU + 0xfc0));
            NOTE("IPI lost", 0, st[o].ack, s);
            stop(0xbad);
        }
    }
}

static void k_map(u32 i, u32 p)
{
    PTK[i] = (0x1000 + p) << 6 | 0x1f;
}

static void k_change(u32 c)
{
    if (!trylock()) {
        return;
    }
    u32 n = rn(8) ? 1 : 40, k[40];
    for (u32 j = 0; j < n; j++) {
        k[j] = rn(NK);
        ver[k[j]] |= 1;
        MB();
        kp[k[j]] = rn(NP);
        k_map(k[j], kp[k[j]]);
    }
    MB();
    u32 f = irq_off();
    if (n == 1) {
        flush_page(KVA(k[0]), mfc0(10, 0) & 0xff);
    } else {
        flush_all();
    }
    irq_on(rn(3));
    (void)f;
    shoot(c, n == 1 ? k[0] : ~0u);
    MB();
    for (u32 j = 0; j < n; j++) {
        if (ver[k[j]] & 1) {
            ver[k[j]]++;
        }
    }
    MB();
    lock = 0;
}

void main(u32 c)
{
    static volatile u32 up1;
    u32 asid = 0, ops = 0, rep = 0;
    if (!c) {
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
        for (int p = 0; p < NP; p++) {
            R32(PG(p)) = 0xa5000000u + p;
        }
        for (int i = 0; i < NK; i++) {
            kp[i] = i;
            k_map(i, i);
        }
        rs[0] = PARAM[P_SEED] * 2654435761u + 1;
        rs[1] = PARAM[P_SEED] * 40503u + 77;
        R32(CCU + 0xf00) = (u32)start1;
        R32(CCU + 0x40) = 0;
    }
    mtc0(0, 5, 0);
    mtc0(0, 6, 0);
    asm volatile("mtc0 $0,$10; ehb");
    flush_all();
    for (int a = 0; a < NA; a++) {
        for (int i = 0; i < NU; i++) {
            up[c][a][i] = rn(NP);
            PT(c, a)
            [(VA(i) >> 13) * 2 + (i & 1)] = (0x1000 + up[c][a][i]) << 6 | 0x1e;
        }
    }
    if (c) {
        up1 = 1;
    } else {
        while (!up1) {
        }
        R32(CCU + 0x160) = 3;
        R32(CCU + 0xfc0) = 3;
        ps("start\n");
    }
    irq_on(1);
    for (;;) {
        u32 k = rn(1000), i, e;
        if (dead) {
            for (;;) {
            }
        }
        if (!c) {
            RESULT[12] = ++ops;
            if (ops == PARAM[P_OPS]) {
                stop(0x600d);
            }
        }
        if (!c && !(ops % 2000000)) {
            ps("ok ");
            px(++rep);
            px(st[0].irqs);
            px(st[1].irqs);
            px(st[0].soft);
            ps("\n");
        }
        if (k < 300) {
            i = rn(NK);
            if (rnd() & 1) {
                i &= 15;
            }
            u32 v1 = ver[i];
            MB();
            u32 p = kp[i];
            MB();
            u32 v = a_rd(KVA(i), &e);
            MB();
            if (!(v1 & 1) && ver[i] == v1 && (v != 0xa5000000u + p || e)) {
                ps("BAD kernel page cpu/i/got/want/fault ");
                px(c);
                px(i);
                px(v);
                px(p);
                px(e);
                NOTE("kernel page", KVA(i), v, p);
                stop(0xbad);
            }
        } else if (k < 700) {
            i = rn(NU);
            u32 v = a_rd(VA(i), &e);
            if (v != 0xa5000000u + up[c][asid][i] || e) {
                ps("BAD page cpu/asid/i/got/want/fault ");
                px(c);
                px(asid);
                px(i);
                px(v);
                px(up[c][asid][i]);
                px(e);
                NOTE("page", VA(i), v, up[c][asid][i]);
                stop(0xbad);
            }
        } else if (k < 760) {
            asid = rn(NA);
            irq_off();
            mtc0(asid, 10, 0);
            irq_on(rn(3));
        } else if (k < 800) {
            u32 a = rnd() & 1 ? asid : rn(NA);
            i = rn(NU);
            irq_off();
            up[c][a][i] = rn(NP);
            PT(c, a)
            [(VA(i) >> 13) * 2 + (i & 1)] = (0x1000 + up[c][a][i]) << 6 | 0x1e;
            flush_page(VA(i), a);
            irq_on(rn(3));
        } else if (k < 830) {
            k_change(c);
        } else if (k < 900) {
            irq_off();
            for (u32 n = rn(50); n; n--) {
                asm volatile("");
            }
            irq_on(rn(3));
        } else if (k < 930 && !PARAM[P_INV]) {
            u32 b = st[c].soft;
            irq_off();
            mtc0(0x100, 13, 0);
            irq_on(rn(3));
            if (st[c].soft != b + 1) {
                ps("BAD soft irq cpu/got/want ");
                px(c);
                px(st[c].soft);
                px(b + 1);
                NOTE("soft irq", c, st[c].soft, b + 1);
                stop(0xbad);
            }
        } else if (k < 935 && !PARAM[P_INV]) {
            /* WAIT till the other core asks for something or this one's
             * software interrupt */
            irq_off();
            if (rnd() & 1) {
                mtc0(0x100, 13, 0);
            }
            if (mfc0(13, 0) & 0x100) {
                asm volatile("wait");
            }
            irq_on(rn(3));
        } else {
            (void)R32(CCU + 0x140);
        }
    }
}
