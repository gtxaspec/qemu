/*
 * QTest testcase for host I/O errors on an SD card or eMMC
 *
 * blkdebug fails one sector for reads and one for writes. The MSC (T31) and
 * the SDHCI (T41) have to report the block the card did not send or store,
 * the card status has to say why, and the card stays usable.
 *
 * Copyright (C) 2027 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qemu/cutils.h"
#include "qemu/units.h"
#include "qobject/qdict.h"

#define MSC_BASE        0x13450000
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
#define DMAC            0x44
#define DMANDA          0x48
#define STAT_CRC_READ       (1u << 4)
#define STAT_CRC_WRITE      (1u << 2)
#define STAT_DATA_TRAN_DONE (1u << 12)
#define IFLG_TRAN_DONE      (1u << 0)
#define IFLG_CRC_READ       (1u << 11)
#define IFLG_CRC_WRITE      (1u << 10)
#define IFLG_DMAEND         (1u << 16)
#define IFLG_DMA_DATA_DONE  (1u << 31)

/* PDMA channel 31, for the MSC's common DMA */
#define PDMA            0x13420000
#define CH(r)           (PDMA + 31 * 0x20 + (r))
#define DSA             0x00
#define DTA             0x04
#define DTC             0x08
#define DRT             0x0c
#define DCS             0x10
#define DCM             0x14
#define PDMA_DMAC       (PDMA + 0x1000)
#define REQ_TX          0x1a
#define REQ_RX          0x1b
#define DCM_SAI_W       0x00800000
#define DCM_DAI_W       0x00400000

/* SDHCI */
#define SDHC_SYSAD      0x00
#define SDHC_BLKSIZE    0x04
#define SDHC_BLKCNT     0x06
#define SDHC_ARG        0x08
#define SDHC_TRNMOD     0x0c
#define SDHC_CMD        0x0e
#define SDHC_RSP        0x10
#define SDHC_DATA       0x20
#define SDHC_HOSTCTL    0x28
#define SDHC_PWRCON     0x29
#define SDHC_CLKCON     0x2c
#define SDHC_SWRST      0x2f
#define SDHC_INT        0x30
#define SDHC_INT_EN     0x34
#define SDHC_ADMAADDR   0x58
#define INT_CMD         (1u << 0)
#define INT_TRSCMP      (1u << 1)
#define INT_TIMEOUT     (1u << 16)
#define INT_DATA_TIMEOUT (1u << 20)
#define INT_DATA_CRC    (1u << 21)
#define INT_DATA_ERR    (INT_DATA_TIMEOUT | INT_DATA_CRC)

#define CSR_ERROR       (1u << 19)
#define CSR_ECC_FAILED  (1u << 21)
#define CSR_STATE(r)    (((r) >> 9) & 0xf)
#define STATE_TRANSFER  4
#define STATE_DATA      5
#define STATE_RCV       6

#define BUF             0x00200000
#define DESC            0x00300000

#define BAD_READ        100
#define BAD_WRITE       200

enum { RSP_NONE, RSP_R1, RSP_R1B, RSP_R2, RSP_R3 };

/* How the data moves */
enum {
    PIO,
    DMA,            /* MSC descriptors, SDMA on SDHCI */
    ALT_DMA,        /* MSC common DMA through PDMA, ADMA2 on SDHCI */
};

typedef struct {
    const char *name;
    bool sdhci;
    bool emmc;
} Case;

static const Case cases[] = {
    { "msc/sd", false, false },
    { "msc/emmc", false, true },
    { "sdhci/sd", true, false },
    { "sdhci/emmc", true, true },
};

typedef struct {
    QTestState *qts;
    const Case *c;
    uint32_t base;
    uint32_t rca;
    char *path;
} Host;

static bool command(Host *h, unsigned index, uint32_t arg, int rsp,
                    uint32_t *r)
{
    uint32_t val = 0;

    if (h->c->sdhci) {
        static const uint8_t flags[] = { 0, 0x1a, 0x1b, 0x09, 0x02 };
        uint32_t st;

        qtest_writel(h->qts, h->base + SDHC_INT, ~0u);
        qtest_writel(h->qts, h->base + SDHC_ARG, arg);
        qtest_writew(h->qts, h->base + SDHC_CMD, index << 8 | flags[rsp]);
        st = qtest_readl(h->qts, h->base + SDHC_INT);
        if (st & INT_TIMEOUT) {
            return false;
        }
        val = qtest_readl(h->qts, h->base + SDHC_RSP);
    } else {
        static const uint16_t cmdat[] = { 0x400, 0x401, 0x441, 0x402, 0x403 };
        uint32_t a, b, c;

        qtest_writel(h->qts, h->base + IFLG, ~0u);
        qtest_writel(h->qts, h->base + CMD, index);
        qtest_writel(h->qts, h->base + ARG, arg);
        qtest_writel(h->qts, h->base + CMDAT, cmdat[rsp]);
        qtest_writel(h->qts, h->base + CTRL, 4);
        if (qtest_readl(h->qts, h->base + STAT) & 2) {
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

static uint32_t status(Host *h)
{
    return must(h, 13, h->rca, RSP_R1);
}

static void host_init(Host *h)
{
    if (h->c->sdhci) {
        qtest_writeb(h->qts, h->base + SDHC_PWRCON, 0x0f);
        qtest_writel(h->qts, h->base + SDHC_INT_EN, ~0u);
        qtest_writew(h->qts, h->base + SDHC_CLKCON, 0x0007);
    } else {
        qtest_writel(h->qts, PDMA_DMAC, 1);
    }
}

static void card_init(Host *h)
{
    uint32_t ocr = 0;

    host_init(h);
    must(h, 0, 0, RSP_NONE);
    if (!h->c->emmc) {
        must(h, 8, 0x1aa, RSP_R1);
    }
    for (int i = 0; i < 100 && !(ocr & 0x80000000); i++) {
        if (h->c->emmc) {
            ocr = must(h, 1, 0x40ff8080, RSP_R3);
        } else {
            must(h, 55, 0, RSP_R1);
            ocr = must(h, 41, 0x40ff8000, RSP_R3);
        }
        qtest_clock_step(h->qts, 10 * 1000 * 1000);
    }
    g_assert_cmphex(ocr & 0xc0000000, ==, 0xc0000000);
    must(h, 2, 0, RSP_R2);
    if (h->c->emmc) {
        h->rca = 1 << 16;
        must(h, 3, h->rca, RSP_R1);
    } else {
        h->rca = must(h, 3, 0, RSP_R1) & 0xffff0000;
    }
    must(h, 7, h->rca, RSP_R1B);
}

/* The pattern of sector @s, by generation @gen */
static void fill(uint8_t *buf, unsigned s, unsigned gen)
{
    for (int i = 0; i < 512; i++) {
        buf[i] = gen * 31 + s + i * 7;
    }
}

static char *image_new(void)
{
    char *path = NULL;
    int fd = g_file_open_tmp("ingenic-sderr-XXXXXX", &path, NULL);
    uint8_t buf[512];

    g_assert(fd >= 0);
    g_assert(ftruncate(fd, 4 * GiB) == 0);
    for (unsigned s = 90; s < 220; s++) {
        fill(buf, s, 0);
        g_assert(pwrite(fd, buf, 512, s * 512ULL) == 512);
    }
    close(fd);
    return path;
}

static char *qemu_args(const Case *c, const char *path)
{
    return g_strdup_printf(
        "-machine %s%s "
        "-drive if=sd,format=raw,file.driver=blkdebug,"
        "file.image.driver=file,file.image.filename=%s,"
        "file.inject-error.0.event=none,file.inject-error.0.iotype=read,"
        "file.inject-error.0.sector=%d,"
        "file.inject-error.1.event=none,file.inject-error.1.iotype=write,"
        "file.inject-error.1.sector=%d",
        c->sdhci ? "ingenic-t41" : "ingenic-t31", c->emmc ? ",msc0=emmc" : "",
        path, BAD_READ, BAD_WRITE);
}

static void start(Host *h, const Case *c)
{
    g_autofree char *args = NULL;

    h->c = c;
    h->base = c->sdhci ? SDHCI_BASE : MSC_BASE;
    h->path = image_new();
    args = qemu_args(c, h->path);
    h->qts = qtest_init(args);
    card_init(h);
}

static void finish(Host *h)
{
    qtest_quit(h->qts);
    unlink(h->path);
    g_free(h->path);
}

static void pdma_start(Host *h, uint32_t dsa, uint32_t dta, uint32_t words,
                       uint32_t drt, uint32_t dcm)
{
    qtest_writel(h->qts, CH(DCS), 0);
    qtest_writel(h->qts, CH(DSA), dsa);
    qtest_writel(h->qts, CH(DTA), dta);
    qtest_writel(h->qts, CH(DTC), words);
    qtest_writel(h->qts, CH(DRT), drt);
    qtest_writel(h->qts, CH(DCM), dcm);
    qtest_writel(h->qts, CH(DCS), 0x80000001);
}

/*
 * One data transfer of @n blocks from @sector. Returns true if the
 * controller reported an error, and checks that it then reports no
 * completion. @buf gets what arrived in memory or through the port.
 */
static bool transfer(Host *h, int mode, bool write, uint32_t sector,
                     unsigned n, uint8_t *buf)
{
    unsigned len = n * 512;
    unsigned index = write ? (n > 1 ? 25 : 24) : (n > 1 ? 18 : 17);
    QTestState *qts = h->qts;

    if (mode != PIO) {
        if (write) {
            qtest_memwrite(qts, BUF, buf, len);
        } else {
            qtest_memset(qts, BUF, 0xa5, len);
        }
    }

    if (h->c->sdhci) {
        uint16_t trn = (write ? 0 : 0x10) | (n > 1 ? 0x22 : 0);
        uint32_t st;

        qtest_writeb(qts, h->base + SDHC_SWRST, 0x06);
        qtest_writel(qts, h->base + SDHC_INT, ~0u);
        qtest_writeb(qts, h->base + SDHC_HOSTCTL, mode == ALT_DMA ? 0x10 : 0);
        if (mode == DMA) {
            qtest_writel(qts, h->base + SDHC_SYSAD, BUF);
        } else if (mode == ALT_DMA) {
            /* valid, end, transfer */
            uint32_t desc[] = { cpu_to_le32(len << 16 | 0x23),
                                cpu_to_le32(BUF) };

            qtest_memwrite(qts, DESC, desc, sizeof(desc));
            qtest_writel(qts, h->base + SDHC_ADMAADDR, DESC);
        }
        /* with the largest SDMA boundary, so that it does not pause */
        qtest_writew(qts, h->base + SDHC_BLKSIZE, 0x7000 | 512);
        qtest_writew(qts, h->base + SDHC_BLKCNT, n);
        qtest_writew(qts, h->base + SDHC_TRNMOD, trn | (mode != PIO));
        qtest_writel(qts, h->base + SDHC_ARG, sector);
        qtest_writew(qts, h->base + SDHC_CMD, index << 8 | 0x3a);

        for (unsigned b = 0; mode == PIO && b < n; b++) {
            if (qtest_readl(qts, h->base + SDHC_INT) & INT_DATA_ERR) {
                break;
            }
            for (unsigned i = 0; i < 512; i += 4) {
                if (write) {
                    qtest_writel(qts, h->base + SDHC_DATA,
                                 ldl_le_p(buf + b * 512 + i));
                } else {
                    stl_le_p(buf + b * 512 + i,
                             qtest_readl(qts, h->base + SDHC_DATA));
                }
            }
        }
        st = qtest_readl(qts, h->base + SDHC_INT);
        g_assert_cmphex(st & INT_CMD, ==, INT_CMD);
        if (mode != PIO && !write) {
            qtest_memread(qts, BUF, buf, len);
        }
        if (st & INT_DATA_ERR) {
            g_assert_cmphex(st & INT_DATA_ERR, ==,
                            write ? INT_DATA_CRC : INT_DATA_TIMEOUT);
            g_assert_cmphex(st & INT_TRSCMP, ==, 0);
            /* the driver resets the CMD and DAT lines */
            qtest_writeb(qts, h->base + SDHC_SWRST, 0x06);
            return true;
        }
        g_assert_cmphex(st & INT_TRSCMP, ==, INT_TRSCMP);
        return false;
    } else {
        uint32_t cmdat = write ? 0x419 : 0x409;
        uint32_t iflg, stat;

        qtest_writel(qts, h->base + IFLG, ~0u);
        qtest_writel(qts, h->base + BLKLEN, 512);
        qtest_writel(qts, h->base + NOB, n);
        qtest_writel(qts, h->base + DMAC, mode == ALT_DMA ? 3 : 0);
        if (mode == ALT_DMA) {
            if (write) {
                pdma_start(h, BUF, h->base + TXFIFO, len / 4, REQ_TX,
                           DCM_SAI_W);
            } else {
                pdma_start(h, h->base + RXFIFO, BUF, len / 4, REQ_RX,
                           DCM_DAI_W);
            }
        }
        qtest_writel(qts, h->base + CMD, index);
        qtest_writel(qts, h->base + ARG, sector);
        qtest_writel(qts, h->base + CMDAT, cmdat);
        qtest_writel(qts, h->base + CTRL, 4);

        if (mode == DMA) {
            uint32_t desc[] = { 0, cpu_to_le32(BUF), cpu_to_le32(len),
                                cpu_to_le32(2) /* end */ };

            qtest_memwrite(qts, DESC, desc, sizeof(desc));
            qtest_writel(qts, h->base + DMANDA, DESC);
            qtest_writel(qts, h->base + DMAC, 1);
        } else if (mode == ALT_DMA) {
            /* the channel gets its whole count: nothing waits for it */
            g_assert_cmphex(qtest_readl(qts, CH(DTC)), ==, 0);
        } else {
            for (unsigned i = 0; i < len; i += 4) {
                if (write) {
                    qtest_writel(qts, h->base + TXFIFO, ldl_le_p(buf + i));
                } else {
                    stl_le_p(buf + i, qtest_readl(qts, h->base + RXFIFO));
                }
            }
        }
        if (mode != PIO && !write) {
            qtest_memread(qts, BUF, buf, len);
        }

        iflg = qtest_readl(qts, h->base + IFLG);
        stat = qtest_readl(qts, h->base + STAT);
        if (write) {
            if (!(stat & STAT_CRC_WRITE)) {
                g_assert_cmphex(iflg & IFLG_CRC_WRITE, ==, 0);
                return false;
            }
            g_assert_cmphex(iflg & IFLG_CRC_WRITE, ==, IFLG_CRC_WRITE);
        } else {
            if (!(stat & STAT_CRC_READ)) {
                g_assert_cmphex(iflg & IFLG_CRC_READ, ==, 0);
                if (mode != ALT_DMA) {
                    g_assert_cmphex(iflg & IFLG_TRAN_DONE, ==,
                                    IFLG_TRAN_DONE);
                }
                return false;
            }
            g_assert_cmphex(iflg & IFLG_CRC_READ, ==,
                            IFLG_CRC_READ);
            /* the data phase ends, the DMA does not report done */
            g_assert_cmphex(iflg & (IFLG_DMAEND | IFLG_DMA_DATA_DONE), ==, 0);
            if (mode != ALT_DMA) {
                g_assert_cmphex(iflg & IFLG_TRAN_DONE, ==, IFLG_TRAN_DONE);
                g_assert_cmphex(stat & STAT_DATA_TRAN_DONE, ==,
                                STAT_DATA_TRAN_DONE);
            }
        }
        return true;
    }
}

static void check_read(Host *h, int mode, uint32_t sector, unsigned n)
{
    g_autofree uint8_t *buf = g_malloc(n * 512);
    uint8_t want[512];

    g_assert_false(transfer(h, mode, false, sector, n, buf));
    for (unsigned i = 0; i < n; i++) {
        fill(want, sector + i, 0);
        g_assert_cmpmem(buf + i * 512, 512, want, 512);
    }
    if (n > 1) {
        must(h, 12, 0, RSP_R1B);
    }
    g_assert_cmphex(status(h) & (CSR_ECC_FAILED | CSR_ERROR), ==, 0);
    g_assert_cmpuint(CSR_STATE(status(h)), ==, STATE_TRANSFER);
}

static void host_sector(Host *h, uint32_t sector, unsigned gen)
{
    uint8_t buf[512], want[512];
    int fd = open(h->path, O_RDONLY);

    g_assert(fd >= 0);
    g_assert(pread(fd, buf, 512, sector * 512ULL) == 512);
    close(fd);
    fill(want, sector, gen);
    g_assert_cmpmem(buf, 512, want, 512);
}

static void read_errors(Host *h, int mode)
{
    uint8_t buf[4 * 512], want[512];
    uint32_t r;

    /* one block */
    g_assert_true(transfer(h, mode, false, BAD_READ, 1, buf));
    r = status(h);
    g_assert_cmphex(r & CSR_ECC_FAILED, ==, CSR_ECC_FAILED);
    g_assert_cmpuint(CSR_STATE(r), ==, STATE_TRANSFER);
    /* cleared by reading it */
    g_assert_cmphex(status(h) & CSR_ECC_FAILED, ==, 0);
    check_read(h, mode, BAD_READ - 1, 1);

    /* the third of four: two good blocks, then the error */
    g_assert_true(transfer(h, mode, false, BAD_READ - 2, 4, buf));
    for (int i = 0; i < 2; i++) {
        fill(want, BAD_READ - 2 + i, 0);
        g_assert_cmpmem(buf + i * 512, 512, want, 512);
    }
    /* nothing of the failed block: zeros by the FIFO, or untouched memory */
    if (!h->c->sdhci) {
        g_assert_true(buffer_is_zero(buf + 2 * 512, 2 * 512));
    } else if (mode != PIO) {
        for (int i = 2 * 512; i < 4 * 512; i++) {
            g_assert_cmphex(buf[i], ==, 0xa5);
        }
    }
    r = must(h, 12, 0, RSP_R1B);
    g_assert_cmphex(r & CSR_ECC_FAILED, ==, CSR_ECC_FAILED);
    g_assert_cmpuint(CSR_STATE(r), ==, STATE_DATA);
    g_assert_cmpuint(CSR_STATE(status(h)), ==, STATE_TRANSFER);
    check_read(h, mode, BAD_READ + 1, 3);
}

static void write_errors(Host *h, int mode)
{
    uint8_t buf[4 * 512];
    uint32_t r;

    fill(buf, BAD_WRITE, 1);
    g_assert_true(transfer(h, mode, true, BAD_WRITE, 1, buf));
    r = status(h);
    g_assert_cmphex(r & CSR_ERROR, ==, CSR_ERROR);
    g_assert_cmpuint(CSR_STATE(r), ==, STATE_TRANSFER);
    g_assert_cmphex(status(h) & CSR_ERROR, ==, 0);
    host_sector(h, BAD_WRITE, 0);

    for (int i = 0; i < 4; i++) {
        fill(buf + i * 512, BAD_WRITE - 2 + i, 2);
    }
    g_assert_true(transfer(h, mode, true, BAD_WRITE - 2, 4, buf));
    r = status(h);
    g_assert_cmpuint(CSR_STATE(r), ==, STATE_RCV);
    g_assert_cmphex(r & CSR_ERROR, ==, CSR_ERROR);
    must(h, 12, 0, RSP_R1B);
    /* and again after the stop */
    r = status(h);
    g_assert_cmpuint(CSR_STATE(r), ==, STATE_TRANSFER);
    g_assert_cmphex(r & CSR_ERROR, ==, CSR_ERROR);
    g_assert_cmphex(status(h) & CSR_ERROR, ==, 0);
    /* the blocks before it are stored, none after */
    host_sector(h, BAD_WRITE - 2, 2);
    host_sector(h, BAD_WRITE - 1, 2);
    host_sector(h, BAD_WRITE, 0);
    host_sector(h, BAD_WRITE + 1, 0);

    /* and the card takes a write again */
    fill(buf, BAD_WRITE + 1, 3);
    g_assert_false(transfer(h, mode, true, BAD_WRITE + 1, 1, buf));
    g_assert_cmphex(status(h) & CSR_ERROR, ==, 0);
    host_sector(h, BAD_WRITE + 1, 3);
}

static void test_errors(const Case *c, int mode)
{
    Host h;

    start(&h, c);
    read_errors(&h, mode);
    write_errors(&h, mode);
    finish(&h);
}

static void test_pio(const void *opaque)
{
    test_errors(opaque, PIO);
}

static void test_dma(const void *opaque)
{
    test_errors(opaque, DMA);
}

static void test_alt_dma(const void *opaque)
{
    test_errors(opaque, ALT_DMA);
}

static void wait_migrated(QTestState *qts)
{
    for (int i = 0; i < 3000; i++) {
        QDict *r = qtest_qmp_assert_success_ref(qts,
                                        "{'execute': 'query-migrate'}");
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

/* A snapshot between a failed multi-block read and its CMD12 */
static void test_snapshot(const void *opaque)
{
    uint8_t buf[2 * 512];
    g_autofree char *state = NULL;
    g_autofree char *uri = NULL;
    g_autofree char *args = NULL;
    uint32_t r;
    int fd;
    Host h;

    fd = g_file_open_tmp("ingenic-sderr-state-XXXXXX", &state, NULL);
    g_assert(fd >= 0);
    close(fd);
    uri = g_strdup_printf("file:%s", state);

    start(&h, opaque);
    g_assert_true(transfer(&h, PIO, false, BAD_READ, 2, buf));
    qtest_qmp_assert_success(h.qts,
        "{'execute': 'migrate', 'arguments': {'uri': %s}}", uri);
    wait_migrated(h.qts);
    qtest_quit(h.qts);

    args = qemu_args(h.c, h.path);
    h.qts = qtest_initf("%s -incoming defer", args);
    qtest_qmp_assert_success(h.qts,
        "{'execute': 'migrate-incoming', 'arguments': {'uri': %s}}", uri);
    wait_migrated(h.qts);
    r = must(&h, 12, 0, RSP_R1B);
    g_assert_cmphex(r & CSR_ECC_FAILED, ==, CSR_ECC_FAILED);
    check_read(&h, PIO, BAD_READ + 1, 1);
    finish(&h);
    unlink(state);
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        GTestDataFunc fn;
    } tests[] = {
        { "pio", test_pio },
        { "dma", test_dma },
        { "alt-dma", test_alt_dma },
        { "snapshot", test_snapshot },
    };

    g_test_init(&argc, &argv, NULL);

    for (int i = 0; i < ARRAY_SIZE(cases); i++) {
        for (int j = 0; j < ARRAY_SIZE(tests); j++) {
            g_autofree char *name =
                g_strdup_printf("ingenic-sderr/%s/%s", tests[j].name,
                                cases[i].name);

            qtest_add_data_func(name, &cases[i], tests[j].fn);
        }
    }
    return g_test_run();
}
