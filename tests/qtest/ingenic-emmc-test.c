/*
 * QTest testcase for an eMMC on the Ingenic MMC controllers
 *
 * msc0=emmc and msc1=emmc solder an eMMC to a slot instead of an SD card,
 * on the MSC (T10 to T31) and on the SDHCI (T32, T33, T40, T41, A1): it
 * is identified through CMD1, sends a 5.1 EXT_CSD, holds what is written
 * to it and has no card-detect switch. Its modes, cache flush, TRIM, erase
 * groups and HS200 tuning follow JESD84-B51.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qemu/units.h"
#include "qobject/qdict.h"

#define GPIO            0x10010000
#define MSC_BASE        0x13450000      /* T10 to T31 */
#define SDHCI_BASE      0x13060000

/* MSC */
#define CTRL            0x00
#define STAT            0x04
#define CMDAT           0x0c
#define BLKLEN          0x18
#define NOB             0x1c
#define IFLG            0x28
#define CMD             0x2c
#define ARG             0x30
#define RES             0x34
#define RXFIFO          0x38
#define TXFIFO          0x3c
#define STAT_TIMEOUT    (1u << 1)

/* SDHCI */
#define SDHC_ARG2       0x00
#define SDHC_BLKSIZE    0x04
#define SDHC_BLKCNT     0x06
#define SDHC_ARG        0x08
#define SDHC_TRNMOD     0x0c
#define SDHC_CMD        0x0e
#define SDHC_RSP        0x10
#define SDHC_DATA       0x20
#define SDHC_PWRCON     0x29
#define SDHC_CLKCON     0x2c
#define SDHC_INT        0x30
#define SDHC_INT_EN     0x34
#define SDHC_CTL2       0x3e
#define INT_CMD         (1u << 0)
#define INT_READ_READY  (1u << 5)
#define INT_TIMEOUT     (1u << 16)
#define CTL2_EXEC       (1 << 6)
#define CTL2_SAMPLED    (1 << 7)

enum { RSP_NONE, RSP_R1, RSP_R1B, RSP_R2, RSP_R3 };

#define CSR_SWITCH_ERROR    (1u << 7)
#define CSR_ERASE_PARAM     (1u << 27)
#define CSR_STATE(r)        (((r) >> 9) & 0xf)
#define STATE_STANDBY       3
#define STATE_TRANSFER      4
#define STATE_SLEEP         10
#define SLEEP               (1u << 15)
#define RCA                 (1u << 16)

typedef struct {
    const char *machine;
    bool sdhci;
    uint32_t stride;            /* between GPIO ports */
    int cd;                     /* the reference board's card-detect pin */
} EmmcCase;

static const EmmcCase cases[] = {
    { "ingenic-t10", false, 0x100, 59 },
    { "ingenic-t20", false, 0x100, 59 },
    { "ingenic-t21", false, 0x1000, 52 },
    { "ingenic-t23", false, 0x1000, 59 },
    { "ingenic-t30", false, 0x1000, 59 },
    { "ingenic-t31", false, 0x1000, 59 },
    { "ingenic-t32", true, 0x1000, 60 },
    { "ingenic-t33", true, 0x1000, 60 },
    { "ingenic-t40", true, 0x1000, 70 },
    { "ingenic-t41", true, 0x1000, 59 },
    { "ingenic-a1", true, 0x1000, 75 },
};

typedef struct {
    QTestState *qts;
    bool sdhci;
    uint32_t base;
} Host;

/* Returns false when nothing answers */
static bool command(Host *h, unsigned index, uint32_t arg, int rsp,
                    uint32_t *r)
{
    uint32_t val = 0;

    if (h->sdhci) {
        static const uint8_t flags[] = { 0, 0x1a, 0x1b, 0x09, 0x02 };
        uint32_t st;

        qtest_writel(h->qts, h->base + SDHC_INT, ~0u);
        qtest_writel(h->qts, h->base + SDHC_ARG, arg);
        qtest_writew(h->qts, h->base + SDHC_CMD, index << 8 | flags[rsp]);
        st = qtest_readl(h->qts, h->base + SDHC_INT);
        if (st & INT_TIMEOUT) {
            return false;
        }
        g_assert_cmphex(st & INT_CMD, ==, INT_CMD);
        val = qtest_readl(h->qts, h->base + SDHC_RSP);
    } else {
        static const uint16_t cmdat[] = { 0x400, 0x401, 0x441, 0x402, 0x403 };
        uint32_t a, b, c;

        qtest_writel(h->qts, h->base + IFLG, ~0u);
        qtest_writel(h->qts, h->base + CMD, index);
        qtest_writel(h->qts, h->base + ARG, arg);
        qtest_writel(h->qts, h->base + CMDAT, cmdat[rsp]);
        qtest_writel(h->qts, h->base + CTRL, 4);
        if (qtest_readl(h->qts, h->base + STAT) & STAT_TIMEOUT) {
            return false;
        }
        if (rsp != RSP_NONE) {
            a = qtest_readl(h->qts, h->base + RES) & 0xffff;
            b = qtest_readl(h->qts, h->base + RES) & 0xffff;
            c = qtest_readl(h->qts, h->base + RES) & 0xffff;
            val = (a << 24) | (b << 8) | (c & 0xff);
        }
    }
    if (r) {
        *r = val;
    }
    return true;
}

static uint32_t must(Host *h, unsigned index, uint32_t arg, int rsp)
{
    uint32_t r = 0;

    g_assert_true(command(h, index, arg, rsp, &r));
    return r;
}

/* One data block of @len bytes, by PIO */
static void data(Host *h, unsigned index, uint32_t arg, void *buf,
                 unsigned len, bool write)
{
    uint8_t *p = buf;

    if (h->sdhci) {
        qtest_writel(h->qts, h->base + SDHC_INT, ~0u);
        qtest_writew(h->qts, h->base + SDHC_BLKSIZE, len);
        qtest_writew(h->qts, h->base + SDHC_BLKCNT, 1);
        qtest_writew(h->qts, h->base + SDHC_TRNMOD, write ? 0 : 0x10);
        qtest_writel(h->qts, h->base + SDHC_ARG, arg);
        qtest_writew(h->qts, h->base + SDHC_CMD, index << 8 | 0x3a);
        g_assert_cmphex(qtest_readl(h->qts, h->base + SDHC_INT) &
                        (INT_CMD | INT_TIMEOUT), ==, INT_CMD);
    } else {
        qtest_writel(h->qts, h->base + IFLG, ~0u);
        qtest_writel(h->qts, h->base + BLKLEN, len);
        qtest_writel(h->qts, h->base + NOB, 1);
        qtest_writel(h->qts, h->base + CMD, index);
        qtest_writel(h->qts, h->base + ARG, arg);
        qtest_writel(h->qts, h->base + CMDAT, write ? 0x419 : 0x409);
        qtest_writel(h->qts, h->base + CTRL, 4);
        g_assert_cmphex(qtest_readl(h->qts, h->base + STAT) & STAT_TIMEOUT,
                        ==, 0);
    }
    for (unsigned i = 0; i < len; i += 4) {
        uint64_t port = h->base + (h->sdhci ? SDHC_DATA :
                                   write ? TXFIFO : RXFIFO);

        if (write) {
            qtest_writel(h->qts, port, ldl_le_p(p + i));
        } else {
            stl_le_p(p + i, qtest_readl(h->qts, port));
        }
    }
}

static void host_init(Host *h, QTestState *qts, bool sdhci, int slot)
{
    h->qts = qts;
    h->sdhci = sdhci;
    h->base = (sdhci ? SDHCI_BASE : MSC_BASE) + slot * 0x10000;
    if (sdhci) {
        qtest_writeb(qts, h->base + SDHC_PWRCON, 0x0f);
        qtest_writel(qts, h->base + SDHC_INT_EN, ~0u);
        qtest_writew(qts, h->base + SDHC_CLKCON, 0x0007);
    }
}

/* CMD0 to CMD7: an eMMC left in transfer state */
static void emmc_init(Host *h)
{
    uint32_t ocr = 0;

    must(h, 0, 0, RSP_NONE);
    /* busy at first, as a part that is still initialising */
    ocr = must(h, 1, 0x40ff8080, RSP_R3);
    g_assert_cmphex(ocr & 0x80000000, ==, 0);
    for (int i = 0; i < 100 && !(ocr & 0x80000000); i++) {
        ocr = must(h, 1, 0x40ff8080, RSP_R3);
        qtest_clock_step(h->qts, 10 * 1000 * 1000);
    }
    /* ready, and addressed by sector */
    g_assert_cmphex(ocr & 0xc0000000, ==, 0xc0000000);
    must(h, 2, 0, RSP_R2);
    must(h, 3, RCA, RSP_R1);
    must(h, 9, RCA, RSP_R2);
    must(h, 7, RCA, RSP_R1B);
}

static void ext_csd(Host *h, uint8_t *buf)
{
    data(h, 8, 0, buf, 512, false);
}

static uint32_t status(Host *h)
{
    return must(h, 13, RCA, RSP_R1);
}

/* CMD6, write byte: returns the card status after it */
static uint32_t emmc_switch(Host *h, unsigned index, unsigned value)
{
    must(h, 6, 3u << 24 | index << 16 | value << 8, RSP_R1B);
    return status(h);
}

static char *image_file(uint64_t size)
{
    char *path = NULL;
    int fd = g_file_open_tmp("ingenic-emmc-XXXXXX", &path, NULL);

    g_assert(fd >= 0);
    g_assert(ftruncate(fd, size) == 0);
    close(fd);
    return path;
}

static void fill(uint8_t *buf, unsigned seed)
{
    for (int i = 0; i < 512; i++) {
        buf[i] = seed + i * 7;
    }
}

static void write_sector(Host *h, uint32_t sector, unsigned seed)
{
    uint8_t buf[512];

    fill(buf, seed);
    data(h, 24, sector, buf, sizeof(buf), true);
}

static void check_sector(Host *h, uint32_t sector, unsigned seed, bool erased)
{
    uint8_t buf[512], want[512] = { 0 };

    if (!erased) {
        fill(want, seed);
    }
    data(h, 17, sector, buf, sizeof(buf), false);
    g_assert_cmpmem(buf, sizeof(buf), want, sizeof(want));
}

static bool pin_high(QTestState *qts, const EmmcCase *c, int pin)
{
    return qtest_readl(qts, GPIO + (pin / 32) * c->stride) &
           (1u << (pin % 32));
}

/* Identified by CMD1, a 5.1 EXT_CSD, written and read back */
static void test_identify(const void *opaque)
{
    const EmmcCase *c = opaque;
    g_autofree char *path = image_file(4 * GiB);
    QTestState *qts = qtest_initf("-machine %s,msc0=emmc "
                                  "-drive file=%s,if=sd,format=raw",
                                  c->machine, path);
    uint8_t csd[512], buf[512], want[512];
    Host h;
    int fd;

    /* soldered: no socket switch pulls the card-detect pin low */
    g_assert_true(pin_high(qts, c, c->cd));

    host_init(&h, qts, c->sdhci, 0);
    emmc_init(&h);
    ext_csd(&h, csd);
    g_assert_cmpuint(csd[192], ==, 8);
    g_assert_cmpuint(ldl_le_p(&csd[212]), ==, 4 * GiB / 512);
    g_assert_cmphex(csd[196], ==, 0x57);
    g_assert_cmpuint(ldl_le_p(&csd[249]), ==, 4096);
    g_assert_cmphex(csd[231], ==, 0x10);

    /* and no eject takes it out */
    qobject_unref(qtest_qmp_assert_failure_ref(qts,
        "{'execute': 'eject', 'arguments': "
        "{'device': 'sd0', 'force': true}}"));
    write_sector(&h, 0x12345, 3);
    check_sector(&h, 0x12345, 3, false);
    qtest_quit(qts);

    fill(want, 3);
    fd = open(path, O_RDONLY);
    g_assert(fd >= 0);
    g_assert_cmpint(pread(fd, buf, 512, 0x12345 * 512ULL), ==, 512);
    g_assert_cmpmem(buf, 512, want, 512);
    close(fd);
    unlink(path);
}

/* The other slot, beside an SD card: and sd-cd wires a switch if asked */
static void test_slots(const void *opaque)
{
    const EmmcCase *c = opaque;
    g_autofree char *sd = image_file(64 * MiB);
    g_autofree char *mmc = image_file(4 * GiB);
    QTestState *qts = qtest_initf("-machine %s,msc1=emmc "
                                  "-drive file=%s,if=sd,format=raw,index=0 "
                                  "-drive file=%s,if=sd,format=raw,index=1",
                                  c->machine, sd, mmc);
    uint32_t r;
    Host h0, h1;

    g_assert_false(pin_high(qts, c, c->cd));

    host_init(&h1, qts, c->sdhci, 1);
    emmc_init(&h1);

    /* slot 0 is an SD card still: no CMD1, but CMD8 echoes */
    host_init(&h0, qts, c->sdhci, 0);
    must(&h0, 0, 0, RSP_NONE);
    g_assert_false(command(&h0, 1, 0x40ff8080, RSP_R3, &r));
    g_assert_cmphex(must(&h0, 8, 0x1aa, RSP_R1), ==, 0x1aa);
    qtest_quit(qts);
    unlink(sd);
    unlink(mmc);
}

static void test_modes(const void *opaque)
{
    const EmmcCase *c = opaque;
    g_autofree char *path = image_file(4 * GiB);
    QTestState *qts = qtest_initf("-machine %s,msc0=emmc "
                                  "-drive file=%s,if=sd,format=raw",
                                  c->machine, path);
    uint8_t csd[512];
    Host h;

    host_init(&h, qts, c->sdhci, 0);
    emmc_init(&h);

    /* 8 bit, HS, HS400's DDR width, the cache, a flush */
    g_assert_cmphex(emmc_switch(&h, 183, 2) & CSR_SWITCH_ERROR, ==, 0);
    g_assert_cmphex(emmc_switch(&h, 185, 1) & CSR_SWITCH_ERROR, ==, 0);
    g_assert_cmphex(emmc_switch(&h, 183, 6) & CSR_SWITCH_ERROR, ==, 0);
    g_assert_cmphex(emmc_switch(&h, 185, 3) & CSR_SWITCH_ERROR, ==, 0);
    g_assert_cmphex(emmc_switch(&h, 33, 1) & CSR_SWITCH_ERROR, ==, 0);
    g_assert_cmphex(emmc_switch(&h, 32, 1) & CSR_SWITCH_ERROR, ==, 0);
    ext_csd(&h, csd);
    g_assert_cmpuint(csd[183], ==, 6);
    g_assert_cmpuint(csd[185], ==, 3);
    g_assert_cmpuint(csd[33], ==, 1);
    g_assert_cmpuint(csd[32], ==, 0);
    g_assert_cmphex(emmc_switch(&h, 185, 4) & CSR_SWITCH_ERROR, ==,
                    CSR_SWITCH_ERROR);
    g_assert_cmphex(emmc_switch(&h, 183, 3) & CSR_SWITCH_ERROR, ==,
                    CSR_SWITCH_ERROR);
    qtest_quit(qts);
    unlink(path);
}

static uint32_t erase(Host *h, uint32_t first, uint32_t last, uint32_t arg)
{
    uint32_t r;

    must(h, 35, first, RSP_R1);
    must(h, 36, last, RSP_R1);
    r = must(h, 38, arg, RSP_R1B);
    return r | status(h);
}

static void test_erase(const void *opaque)
{
    const EmmcCase *c = opaque;
    g_autofree char *path = image_file(4 * GiB);
    QTestState *qts = qtest_initf("-machine %s,msc0=emmc "
                                  "-drive file=%s,if=sd,format=raw,"
                                  "discard=unmap", c->machine, path);
    Host h;

    host_init(&h, qts, c->sdhci, 0);
    emmc_init(&h);
    for (int i = 0; i < 4; i++) {
        write_sector(&h, 8 + i, i + 1);
    }
    /* TRIM, then DISCARD: just those sectors */
    g_assert_cmphex(erase(&h, 9, 9, 1) & CSR_ERASE_PARAM, ==, 0);
    g_assert_cmphex(erase(&h, 10, 10, 3) & CSR_ERASE_PARAM, ==, 0);
    check_sector(&h, 8, 1, false);
    check_sector(&h, 9, 2, true);
    check_sector(&h, 10, 3, true);
    check_sector(&h, 11, 4, false);
    /* no secure erase: refused */
    g_assert_cmphex(erase(&h, 8, 8, 0x80000000) & CSR_ERASE_PARAM, ==,
                    CSR_ERASE_PARAM);
    check_sector(&h, 8, 1, false);

    /* an erase takes the whole group of 512 KiB */
    emmc_switch(&h, 175, 1);
    write_sector(&h, 1023, 5);
    write_sector(&h, 1024, 6);
    erase(&h, 20, 20, 0);
    check_sector(&h, 8, 1, true);
    check_sector(&h, 1023, 5, true);
    check_sector(&h, 1024, 6, false);
    qtest_quit(qts);
    unlink(path);
}

/* HS200's tuning block, and the controller's tuning through it */
static void test_tuning(const void *opaque)
{
    const EmmcCase *c = opaque;
    g_autofree char *path = image_file(4 * GiB);
    QTestState *qts = qtest_initf("-machine %s,msc0=emmc "
                                  "-drive file=%s,if=sd,format=raw",
                                  c->machine, path);
    uint8_t buf[128];
    Host h;

    host_init(&h, qts, true, 0);
    emmc_init(&h);

    emmc_switch(&h, 183, 1);
    data(&h, 21, 0, buf, 64, false);
    g_assert_cmphex((uint32_t)ldl_be_p(buf), ==, 0xff0fff00);
    g_assert_cmphex((uint32_t)ldl_be_p(buf + 60), ==, 0xf77f7bde);
    emmc_switch(&h, 183, 2);
    data(&h, 21, 0, buf, 128, false);
    g_assert_cmphex((uint32_t)ldl_be_p(buf), ==, 0xffff00ff);
    g_assert_cmphex((uint32_t)ldl_be_p(buf + 124), ==, 0x77bbddee);

    qtest_writel(qts, h.base + SDHC_INT, ~0u);
    qtest_writew(qts, h.base + SDHC_CTL2, CTL2_EXEC);
    qtest_writew(qts, h.base + SDHC_BLKSIZE, 128);
    qtest_writew(qts, h.base + SDHC_TRNMOD, 0x10);
    qtest_writew(qts, h.base + SDHC_CMD, 21 << 8 | 0x3a);
    g_assert_cmphex(qtest_readl(qts, h.base + SDHC_INT) & INT_READ_READY, ==,
                    INT_READ_READY);
    g_assert_cmphex(qtest_readw(qts, h.base + SDHC_CTL2) &
                    (CTL2_EXEC | CTL2_SAMPLED), ==, CTL2_SAMPLED);
    /* the card is done sending */
    g_assert_cmpuint(CSR_STATE(status(&h)), ==, STATE_TRANSFER);
    qtest_quit(qts);
    unlink(path);
}

/* Auto CMD23 ends a multi-block read by count, with no CMD12 */
static void test_auto_cmd23(const void *opaque)
{
    const EmmcCase *c = opaque;
    g_autofree char *path = image_file(4 * GiB);
    QTestState *qts = qtest_initf("-machine %s,msc0=emmc "
                                  "-drive file=%s,if=sd,format=raw",
                                  c->machine, path);
    Host h;

    host_init(&h, qts, true, 0);
    emmc_init(&h);

    qtest_writel(qts, h.base + SDHC_INT, ~0u);
    qtest_writew(qts, h.base + SDHC_BLKSIZE, 512);
    qtest_writew(qts, h.base + SDHC_BLKCNT, 2);
    qtest_writel(qts, h.base + SDHC_ARG2, 2);
    qtest_writew(qts, h.base + SDHC_TRNMOD, 0x3a);
    qtest_writel(qts, h.base + SDHC_ARG, 0);
    qtest_writew(qts, h.base + SDHC_CMD, 18 << 8 | 0x3a);
    for (int i = 0; i < 2 * 512; i += 4) {
        qtest_readl(qts, h.base + SDHC_DATA);
    }
    g_assert_cmpuint(CSR_STATE(status(&h)), ==, STATE_TRANSFER);
    qtest_quit(qts);
    unlink(path);
}

/* A 5.0 part, the newest an older 3.10 kernel accepts */
static void test_rev7(const void *opaque)
{
    const EmmcCase *c = opaque;
    g_autofree char *path = image_file(4 * GiB);
    QTestState *qts = qtest_initf("-machine %s,msc0=emmc "
                                  "-global emmc.ext-csd-rev=7 "
                                  "-drive file=%s,if=sd,format=raw",
                                  c->machine, path);
    uint8_t csd[512];
    Host h;

    host_init(&h, qts, c->sdhci, 0);
    emmc_init(&h);
    ext_csd(&h, csd);
    g_assert_cmpuint(csd[192], ==, 7);
    g_assert_cmphex(csd[196], ==, 0x57);
    qtest_quit(qts);
    unlink(path);
}

/* -global asks for the older part */
static void test_rev5(const void *opaque)
{
    const EmmcCase *c = opaque;
    g_autofree char *path = image_file(4 * GiB);
    QTestState *qts = qtest_initf("-machine %s,msc0=emmc "
                                  "-global emmc.ext-csd-rev=5 "
                                  "-drive file=%s,if=sd,format=raw",
                                  c->machine, path);
    uint8_t csd[512];
    Host h;

    host_init(&h, qts, c->sdhci, 0);
    emmc_init(&h);
    ext_csd(&h, csd);
    g_assert_cmpuint(csd[192], ==, 5);
    g_assert_cmphex(csd[196], ==, 0x03);
    g_assert_cmphex(emmc_switch(&h, 185, 2) & CSR_SWITCH_ERROR, ==,
                    CSR_SWITCH_ERROR);
    qtest_quit(qts);
    unlink(path);
}

/* Deselected, then CMD5 to sleep: nothing but CMD0 and CMD5 answers */
static void emmc_sleep(Host *h)
{
    uint32_t r;

    must(h, 7, 0, RSP_NONE);
    g_assert_cmpuint(CSR_STATE(must(h, 5, RCA | SLEEP, RSP_R1B)), ==,
                     STATE_STANDBY);
    g_assert_false(command(h, 13, RCA, RSP_R1, &r));
    g_assert_false(command(h, 7, RCA, RSP_R1B, &r));
    g_assert_false(command(h, 1, 0x40ff8080, RSP_R3, &r));
}

/* CMD5 back to standby, and the sector is still there */
static void emmc_awake(Host *h)
{
    g_assert_cmpuint(CSR_STATE(must(h, 5, RCA, RSP_R1B)), ==, STATE_SLEEP);
    g_assert_cmpuint(CSR_STATE(status(h)), ==, STATE_STANDBY);
    must(h, 7, RCA, RSP_R1B);
    check_sector(h, 100, 9, false);
}

static void wait_migrated(QTestState *qts, const char *query)
{
    for (int i = 0; i < 3000; i++) {
        QDict *r = qtest_qmp_assert_success_ref(qts, "{'execute': %s}", query);
        const char *s = qdict_get_try_str(r, "status");
        bool done = s && !strcmp(s, "completed");

        g_assert_cmpstr(s, !=, "failed");
        qobject_unref(r);
        if (done) {
            return;
        }
        g_usleep(10 * 1000);
    }
    g_assert_not_reached();
}

static void test_sleep(const void *opaque)
{
    const EmmcCase *c = opaque;
    g_autofree char *path = image_file(4 * GiB);
    g_autofree char *state = image_file(0);
    g_autofree char *uri = g_strdup_printf("file:%s", state);
    g_autofree char *args = g_strdup_printf("-machine %s,msc0=emmc "
                                            "-drive file=%s,if=sd,format=raw",
                                            c->machine, path);
    QTestState *qts = qtest_init(args);
    Host h;

    host_init(&h, qts, c->sdhci, 0);
    emmc_init(&h);
    write_sector(&h, 100, 9);

    emmc_sleep(&h);
    emmc_awake(&h);

    /* CMD0 with either argument resets it */
    for (int i = 0; i < 2; i++) {
        emmc_sleep(&h);
        must(&h, 0, i ? 0xf0f0f0f0 : 0, RSP_NONE);
        emmc_init(&h);
        g_assert_cmpuint(CSR_STATE(status(&h)), ==, STATE_TRANSFER);
        check_sector(&h, 100, 9, false);
    }

    /* asleep in a snapshot */
    emmc_sleep(&h);
    qtest_qmp_assert_success(qts,
        "{'execute': 'migrate', 'arguments': {'uri': %s}}", uri);
    wait_migrated(qts, "query-migrate");
    qtest_quit(qts);

    qts = qtest_initf("%s -incoming defer", args);
    qtest_qmp_assert_success(qts,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    wait_migrated(qts, "query-migrate");
    h.qts = qts;
    g_assert_false(command(&h, 13, RCA, RSP_R1, NULL));
    emmc_awake(&h);
    qtest_quit(qts);
    unlink(state);
    unlink(path);
}

/* Without the option the slot has an SD card, which has no CMD1 */
static void test_sd_default(const void *opaque)
{
    const EmmcCase *c = opaque;
    g_autofree char *path = image_file(64 * MiB);
    QTestState *qts = qtest_initf("-machine %s "
                                  "-drive file=%s,if=sd,format=raw",
                                  c->machine, path);
    uint32_t r;
    Host h;

    host_init(&h, qts, c->sdhci, 0);
    must(&h, 0, 0, RSP_NONE);
    g_assert_false(command(&h, 1, 0x40ff8080, RSP_R3, &r));
    g_assert_cmphex(must(&h, 8, 0x1aa, RSP_R1), ==, 0x1aa);
    g_assert_false(pin_high(qts, c, c->cd));
    qtest_quit(qts);
    unlink(path);
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        GTestDataFunc fn;
        bool each;              /* else one of each controller */
    } tests[] = {
        { "identify", test_identify, true },
        { "slots", test_slots, true },
        { "sd-default", test_sd_default, true },
        { "modes", test_modes },
        { "erase", test_erase },
        { "rev5", test_rev5 },
        { "rev7", test_rev7 },
        { "sleep", test_sleep },
        { "tuning", test_tuning },
        { "auto-cmd23", test_auto_cmd23 },
    };

    g_test_init(&argc, &argv, NULL);

    for (int i = 0; i < ARRAY_SIZE(cases); i++) {
        const char *m = cases[i].machine + 8;

        for (int j = 0; j < ARRAY_SIZE(tests); j++) {
            g_autofree char *name = NULL;

            if (!tests[j].each && strcmp(m, "t31") && strcmp(m, "t41") &&
                strcmp(m, "a1")) {
                continue;
            }
            if ((tests[j].fn == test_tuning ||
                 tests[j].fn == test_auto_cmd23) && !cases[i].sdhci) {
                continue;
            }
            name = g_strdup_printf("ingenic-emmc/%s/%s", tests[j].name, m);
            qtest_add_data_func(name, &cases[i], tests[j].fn);
        }
    }
    return g_test_run();
}
