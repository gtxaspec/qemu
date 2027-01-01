/*
 * QTest testcase for the ATBM6461 machine's end of the link to a camera
 * SoC's QEMU (protocol: include/hw/misc/atbm-hera-link.h)
 *
 * The test is the camera SoC: it connects to the chip's link socket, answers
 * its hello and plays the SDIO card's requests. The chip runs under qtest
 * with a blank flash of the test's own, so no firmware is involved: the HIF
 * block answers, and its registers, the chip's memory windows and the
 * GPIO pads are reached the way the host driver reaches them.
 *
 * The hold tests run a few instructions of their own as the bootloader,
 * under TCG, and watch the core stop and start again.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qapi/error.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "qemu/sockets.h"
#include "hw/misc/atbm-hera-link.h"

/* function 1's registers (4 bytes each) and the chip's HIF CONFIG */
#define F_CONFIG        0x00
#define F_BASE          0x10
#define F_AHB           0x0c
#define F_QUEUE         0x08
#define CFG_CPU_RESET   0x4000
#define HIF             0x0ab00000
#define H_CONFIG        0x134
#define SRAM            0x09000000
#define GPIO            0x16800000
#define G_DIR0          0x28
#define G_DOUT          0x24
#define SMU             0x16100000
#define SMU_CPU_CTRL    0x1000
#define CPU_CTRL_HOLD   0x100
#define WRTC_CTRL       0x10f4
#define WRTC_LOAD       0x10f8
#define WDT1            0x16600000
#define WDT_CTRL        0x10
#define WDT_WEN         0x18
#define WDT_UNIT        0x20

static void put(int fd, uint32_t type, uint32_t a, uint32_t b, uint32_t c,
                const void *payload, size_t len)
{
    AtbmHeraLinkMsg m = {
        .type = cpu_to_le32(type), .a = cpu_to_le32(a),
        .b = cpu_to_le32(b), .c = cpu_to_le32(c),
    };

    g_assert_cmpint(write(fd, &m, sizeof(m)), ==, sizeof(m));
    if (len) {
        g_assert_cmpint(write(fd, payload, len), ==, len);
    }
}

static void get(int fd, AtbmHeraLinkMsg *m)
{
    AtbmHeraLinkMsg r;

    g_assert_cmpint(read(fd, &r, sizeof(r)), ==, sizeof(r));
    m->type = le32_to_cpu(r.type);
    m->a = le32_to_cpu(r.a);
    m->b = le32_to_cpu(r.b);
    m->c = le32_to_cpu(r.c);
}

/*
 * The answer to a request: IRQ and PAD messages the request caused come
 * first, in order, then the DATA (with its payload) or the ACK
 */
static void answer(int fd, AtbmHeraLinkMsg *m, void *payload, size_t len)
{
    do {
        get(fd, m);
    } while (m->type == AHL_IRQ || m->type == AHL_PAD);
    if (m->type == AHL_DATA) {
        g_assert_cmpuint(m->c, ==, len);
        for (size_t got = 0; got < len;) {
            ssize_t n = read(fd, (uint8_t *)payload + got, len - got);

            g_assert_cmpint(n, >, 0);
            got += n;
        }
    }
}

static uint32_t f1_read32(int fd, uint32_t reg)
{
    AtbmHeraLinkMsg m;
    uint8_t b[4];

    put(fd, AHL_SDIO_READ, 1, reg, 4 | ATBM_HERA_LINK_INCR, NULL, 0);
    answer(fd, &m, b, 4);
    g_assert_cmpint(m.type, ==, AHL_DATA);
    return ldl_le_p(b);
}

static void f1_write32(int fd, uint32_t reg, uint32_t val)
{
    AtbmHeraLinkMsg m;
    uint8_t b[4];

    stl_le_p(b, val);
    put(fd, AHL_SDIO_WRITE, 1, reg, 4 | ATBM_HERA_LINK_INCR, b, 4);
    answer(fd, &m, NULL, 0);
    g_assert_cmpint(m.type, ==, AHL_ACK);
}

static QTestState *chip(const char *flash, const char *sock)
{
    return qtest_initf("-machine atbm6461 -serial null -serial null "
                       "-drive if=mtd,format=raw,file=%s,snapshot=on "
                       "-chardev socket,id=hl,path=%s,server=on,wait=off "
                       "-global atbm-hera-link.chardev=hl", flash, sock);
}

static void test_link(void)
{
    g_autofree char *flash = g_strdup_printf("%s/atbm6461-link-%d.bin",
                                             g_get_tmp_dir(), getpid());
    g_autofree char *sock = g_strdup_printf("%s/atbm6461-link-%d.sock",
                                            g_get_tmp_dir(), getpid());
    AtbmHeraLinkMsg m;
    QTestState *qts;
    int fd, flash_fd = open(flash, O_CREAT | O_RDWR, 0600);

    g_assert_cmpint(flash_fd, >=, 0);
    g_assert_cmpint(ftruncate(flash_fd, 4 * 1024 * 1024), ==, 0);
    close(flash_fd);
    qts = chip(flash, sock);
    fd = unix_connect(sock, &error_abort);

    /* the chip opens with HELLO, the SoC answers */
    get(fd, &m);
    g_assert_cmpint(m.type, ==, AHL_HELLO);
    g_assert_cmpint(m.c, ==, ATBM_HERA_LINK_VERSION);
    put(fd, AHL_HELLO, 0, 0, ATBM_HERA_LINK_VERSION, NULL, 0);

    /* function 1 reaches the HIF block's CONFIG, which the chip sees too */
    f1_write32(fd, F_CONFIG, 0x00030000);
    g_assert_cmphex(qtest_readl(qts, HIF + H_CONFIG) & 0x00030000, ==,
                    0x00030000);
    g_assert_cmphex(f1_read32(fd, F_CONFIG) & 0x00030000, ==, 0x00030000);

    /* the SRAM window: the SoC writes the chip's memory, the chip reads it */
    f1_write32(fd, F_BASE, SRAM + 0x100);
    f1_write32(fd, F_AHB, 0x6461a55a);
    g_assert_cmphex(qtest_readl(qts, SRAM + 0x100), ==, 0x6461a55a);

    /* a pad the chip drives reaches the SoC */
    qtest_writel(qts, GPIO + G_DIR0, 1u << 23);
    qtest_writel(qts, GPIO + G_DOUT, 1u << 23);
    do {
        get(fd, &m);
    } while (m.type != AHL_PAD || m.a != 23);
    g_assert_cmpint(m.c, ==, 1);

    close(fd);
    unlink(sock);
    unlink(flash);
    qtest_quit(qts);
}

/* The chip tells the SoC when it restarts, if the SoC can take it */
static void chip_up(const char *flash, const char *sock, uint32_t caps,
                    QTestState **qts, int *fd)
{
    AtbmHeraLinkMsg m;

    *qts = chip(flash, sock);
    *fd = unix_connect(sock, &error_abort);
    get(*fd, &m);
    g_assert_cmpint(m.type, ==, AHL_HELLO);
    put(*fd, AHL_HELLO, caps, 0, ATBM_HERA_LINK_VERSION, NULL, 0);
}

/* the CHIP_RESET that comes before the answer to a request, or 0 */
static uint32_t next_chip_reset(int fd)
{
    AtbmHeraLinkMsg m;
    uint32_t reason = 0;

    put(fd, AHL_SDIO_READ, 1, F_CONFIG, 4 | ATBM_HERA_LINK_INCR, NULL, 0);
    for (;;) {
        uint8_t b[4];

        get(fd, &m);
        if (m.type == AHL_CHIP_RESET) {
            g_assert_cmpuint(reason, ==, 0);
            reason = m.a;
        } else if (m.type == AHL_DATA) {
            g_assert_cmpint(read(fd, b, 4), ==, 4);
            return reason;
        }
    }
}

/* Hardware_Reboot()'s last call: the wdt_rtc, 100 counts at 100 kHz */
static void wdt_rtc_reboot(QTestState *qts)
{
    qtest_writel(qts, SMU + WRTC_CTRL, 0xa5a50002);
    qtest_writel(qts, SMU + WRTC_LOAD, 100);
    qtest_writel(qts, SMU + WRTC_CTRL, 0xa5a50001);
    qtest_clock_step(qts, 1000000);
    qtest_qmp_eventwait(qts, "RESET");
}

static void test_chip_reset(void)
{
    g_autofree char *flash = g_strdup_printf("%s/atbm6461-cr-%d.bin",
                                             g_get_tmp_dir(), getpid());
    g_autofree char *sock = g_strdup_printf("%s/atbm6461-cr-%d.sock",
                                            g_get_tmp_dir(), getpid());
    QTestState *qts;
    int fd, flash_fd = open(flash, O_CREAT | O_RDWR, 0600);

    g_assert_cmpint(flash_fd, >=, 0);
    g_assert_cmpint(ftruncate(flash_fd, 4 * 1024 * 1024), ==, 0);
    close(flash_fd);

    /* a SoC without the capability is told nothing */
    chip_up(flash, sock, 0, &qts, &fd);
    wdt_rtc_reboot(qts);
    g_assert_cmpuint(next_chip_reset(fd), ==, 0);
    close(fd);
    qtest_quit(qts);

    chip_up(flash, sock, ATBM_HERA_LINK_CAP_CHIP_RESET, &qts, &fd);
    /* the first word is that it has started */
    g_assert_cmpuint(next_chip_reset(fd), ==, AHL_CHIP_RESET_COLD);

    /* the firmware's reboot, through the wdt_rtc */
    wdt_rtc_reboot(qts);
    g_assert_cmpuint(next_chip_reset(fd), ==, AHL_CHIP_RESET_WDT);

    /* the last stage of a watchdog: 64 clocks, then 16 and 16 */
    qtest_writel(qts, WDT1 + WDT_WEN, 0x5aa5);
    qtest_writel(qts, WDT1 + WDT_UNIT, 1 | 1 << 10 | 1 << 20);
    qtest_writel(qts, WDT1 + WDT_WEN, 0x5aa5);
    qtest_writel(qts, WDT1 + WDT_CTRL, 0x1 | 0x2 | 0x10);
    qtest_clock_step(qts, 3000);
    qtest_qmp_eventwait(qts, "RESET");
    g_assert_cmpuint(next_chip_reset(fd), ==, AHL_CHIP_RESET_WDT);

    close(fd);
    unlink(sock);
    unlink(flash);
    qtest_quit(qts);
}

/* the guest's words, in SRAM */
#define BOOTS           (SRAM + 0)      /* times it started from the top */
#define COUNT           (SRAM + 4)      /* counts while the core runs */
#define SELF_HOLD       (SRAM + 8)      /* set: the guest holds itself */

#define T0              5
#define T1              6
#define T2              7

static uint32_t rv_lui(int rd, uint32_t imm20)
{
    return imm20 << 12 | rd << 7 | 0x37;
}

static uint32_t rv_addi(int rd, int rs1, int imm)
{
    return imm << 20 | rs1 << 15 | rd << 7 | 0x13;
}

static uint32_t rv_lw(int rd, int rs1, int imm)
{
    return imm << 20 | rs1 << 15 | 2 << 12 | rd << 7 | 0x03;
}

static uint32_t rv_sw(int rs2, int rs1, int imm)
{
    return (imm >> 5) << 25 | rs2 << 20 | rs1 << 15 | 2 << 12 |
           (imm & 0x1f) << 7 | 0x23;
}

/* beq rs1, x0 and jal x0, both backwards by @back instructions */
static uint32_t rv_beqz_back(int rs1, int back)
{
    uint32_t off = -4 * back;

    return (off >> 12 & 1) << 31 | (off >> 5 & 0x3f) << 25 | rs1 << 15 |
           (off >> 1 & 0xf) << 8 | (off >> 11 & 1) << 7 | 0x63;
}

static uint32_t rv_j_back(int back)
{
    uint32_t off = -4 * back;

    return (off >> 20 & 1) << 31 | (off >> 1 & 0x3ff) << 21 |
           (off >> 11 & 1) << 20 | (off >> 12 & 0xff) << 12 | 0x6f;
}

/* a flash whose bootloader counts, and holds itself when asked to */
static void make_counting_flash(const char *path)
{
    const uint32_t code[] = {
        rv_lui(T0, SRAM >> 12),
        rv_lw(T1, T0, BOOTS - SRAM),
        rv_addi(T1, T1, 1),
        rv_sw(T1, T0, BOOTS - SRAM),
        /* loop: */
        rv_lw(T1, T0, COUNT - SRAM),
        rv_addi(T1, T1, 1),
        rv_sw(T1, T0, COUNT - SRAM),
        rv_lw(T2, T0, SELF_HOLD - SRAM),
        rv_beqz_back(T2, 4),
        rv_sw(0, T0, SELF_HOLD - SRAM),
        rv_lui(T1, HIF >> 12),
        rv_lui(T2, CFG_CPU_RESET >> 12),
        rv_sw(T2, T1, H_CONFIG),
        rv_j_back(9),
    };
    int fd = open(path, O_CREAT | O_RDWR, 0600);

    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, 4 * 1024 * 1024), ==, 0);
    for (int i = 0; i < ARRAY_SIZE(code); i++) {
        uint32_t insn = cpu_to_le32(code[i]);

        g_assert_cmpint(pwrite(fd, &insn, 4, 0x1000 + 4 * i), ==, 4);
    }
    close(fd);
}

static void assert_stands_still(QTestState *qts)
{
    uint32_t count;

    /* a hold from outside takes the core out of its loop a little later */
    g_usleep(20 * 1000);
    count = qtest_readl(qts, COUNT);
    g_usleep(50 * 1000);
    g_assert_cmpuint(qtest_readl(qts, COUNT), ==, count);
}

static void assert_runs(QTestState *qts, uint32_t boots)
{
    uint32_t count;
    int t;

    for (t = 0; t < 3000 && qtest_readl(qts, BOOTS) != boots; t++) {
        g_usleep(10 * 1000);
    }
    g_assert_cmpuint(qtest_readl(qts, BOOTS), ==, boots);
    count = qtest_readl(qts, COUNT);
    for (t = 0; t < 3000 && qtest_readl(qts, COUNT) == count; t++) {
        g_usleep(10 * 1000);
    }
    g_assert_cmpuint(qtest_readl(qts, COUNT), !=, count);
    g_assert_cmpuint(qtest_readl(qts, BOOTS), ==, boots);
}

/* the three lines that hold the core: the HIF, the SMU and the SoC */
enum { BY_HIF, BY_SMU, BY_LINK, N_BY };

static void hold(QTestState *qts, int fd, int by, bool on)
{
    AtbmHeraLinkMsg m;

    switch (by) {
    case BY_HIF:
        qtest_writel(qts, HIF + H_CONFIG, on ? CFG_CPU_RESET : 0);
        break;
    case BY_SMU:
        qtest_writel(qts, SMU + SMU_CPU_CTRL, on ? CPU_CTRL_HOLD : 0);
        break;
    default:
        put(fd, AHL_RESET, 0, 0, on, NULL, 0);
        /* answered once the reset line has been seen */
        put(fd, AHL_SDIO_READ, 1, F_CONFIG, 4 | ATBM_HERA_LINK_INCR, NULL, 0);
        do {
            uint8_t b[4];

            get(fd, &m);
            if (m.type == AHL_DATA) {
                g_assert_cmpint(read(fd, b, 4), ==, 4);
            }
        } while (m.type != AHL_DATA);
        break;
    }
}

typedef struct {
    char *flash, *sock;
    QTestState *qts;
    int fd;
} Chip;

static void counting_chip(Chip *c, const char *accel, bool with_link,
                          const char *args)
{
    g_autofree char *link = NULL;
    AtbmHeraLinkMsg m;

    c->flash = g_strdup_printf("%s/atbm6461-hold-%d.bin", g_get_tmp_dir(),
                               getpid());
    c->sock = g_strdup_printf("%s/atbm6461-hold-%d.sock", g_get_tmp_dir(),
                              getpid());
    make_counting_flash(c->flash);
    if (with_link) {
        link = g_strdup_printf("-chardev socket,id=hl,path=%s,server=on,"
                               "wait=off -global atbm-hera-link.chardev=hl",
                               c->sock);
    }
    c->qts = qtest_initf("-machine atbm6461 -serial null -serial null %s "
                         "-drive if=mtd,format=raw,file=%s,snapshot=on %s %s",
                         accel, c->flash, link ?: "", args);
    c->fd = -1;
    if (with_link) {
        c->fd = unix_connect(c->sock, &error_abort);
        get(c->fd, &m);
        g_assert_cmpint(m.type, ==, AHL_HELLO);
        put(c->fd, AHL_HELLO, 0, 0, ATBM_HERA_LINK_VERSION, NULL, 0);
    }
    assert_runs(c->qts, 1);
}

static void counting_chip_done(Chip *c)
{
    if (c->fd >= 0) {
        close(c->fd);
    }
    qtest_quit(c->qts);
    unlink(c->sock);
    unlink(c->flash);
    g_free(c->sock);
    g_free(c->flash);
}

static void test_hold(const void *accel)
{
    uint32_t boots = 1;
    Chip c;

    counting_chip(&c, accel, true, "");
    for (int i = 0; i < 20; i++) {
        hold(c.qts, c.fd, i % N_BY, true);
        assert_stands_still(c.qts);
        hold(c.qts, c.fd, i % N_BY, false);
        assert_runs(c.qts, ++boots);
    }

    /* one line let go while another holds: still held */
    hold(c.qts, c.fd, BY_HIF, true);
    hold(c.qts, c.fd, BY_SMU, true);
    hold(c.qts, c.fd, BY_HIF, false);
    assert_stands_still(c.qts);
    hold(c.qts, c.fd, BY_SMU, false);
    assert_runs(c.qts, ++boots);

    /* back to back: the last level counts */
    for (int i = 0; i < 20; i++) {
        hold(c.qts, c.fd, BY_HIF, true);
        hold(c.qts, c.fd, BY_HIF, false);
        hold(c.qts, c.fd, BY_HIF, true);
    }
    assert_stands_still(c.qts);
    boots = qtest_readl(c.qts, BOOTS);
    for (int i = 0; i < 20; i++) {
        hold(c.qts, c.fd, BY_HIF, false);
        hold(c.qts, c.fd, BY_HIF, true);
        hold(c.qts, c.fd, BY_HIF, false);
    }
    g_usleep(100 * 1000);
    boots = qtest_readl(c.qts, BOOTS);
    assert_runs(c.qts, boots);

    /* the core writes its own hold */
    qtest_writel(c.qts, SELF_HOLD, 1);
    for (int t = 0; t < 3000 && qtest_readl(c.qts, SELF_HOLD); t++) {
        g_usleep(10 * 1000);
    }
    assert_stands_still(c.qts);
    g_assert_cmphex(qtest_readl(c.qts, HIF + H_CONFIG), ==, CFG_CPU_RESET);
    hold(c.qts, c.fd, BY_HIF, false);
    assert_runs(c.qts, boots + 1);
    counting_chip_done(&c);
}

static void system_reset(QTestState *qts)
{
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    qtest_qmp_eventwait(qts, "RESET");
}

/*
 * A system reset takes the chip's own holds away with its registers, not
 * the SoC's; memory comes up zeroed, so the guest counts one start
 */
static void test_hold_reset(const void *accel)
{
    Chip c;

    counting_chip(&c, accel, true, "");
    for (int by = BY_HIF; by < BY_LINK; by++) {
        hold(c.qts, c.fd, by, true);
        system_reset(c.qts);
        assert_runs(c.qts, 1);
    }

    hold(c.qts, c.fd, BY_LINK, true);
    system_reset(c.qts);
    assert_stands_still(c.qts);
    g_assert_cmpuint(qtest_readl(c.qts, BOOTS), ==, 0);
    hold(c.qts, c.fd, BY_LINK, false);
    assert_runs(c.qts, 1);

    /* the SoC powers the chip up with its reset pin held */
    hold(c.qts, c.fd, BY_LINK, true);
    put(c.fd, AHL_POWER, 0, 0, 0, NULL, 0);
    put(c.fd, AHL_POWER, 0, 0, 1, NULL, 0);
    qtest_qmp_eventwait(c.qts, "RESET");
    assert_stands_still(c.qts);
    g_assert_cmpuint(qtest_readl(c.qts, BOOTS), ==, 0);
    hold(c.qts, c.fd, BY_LINK, false);
    assert_runs(c.qts, 1);
    counting_chip_done(&c);
}

/*
 * The camera SoC's reset pin resets the chip's devices: what the last run
 * armed takes no more of the host's writes, during the hold or after it
 */
static void test_pin_reset(const void *accel)
{
    const uint32_t buf = SRAM + 0x1000;
    /* armed, the offset in words */
    const uint32_t desc = 0x20000 | 0x400;
    Chip c;

    counting_chip(&c, accel, true, "");
    qtest_writel(c.qts, HIF, desc);
    f1_write32(c.fd, F_QUEUE, 0xaaaaaaaa);
    g_assert_cmphex(qtest_readl(c.qts, buf), ==, 0xaaaaaaaa);

    qtest_writel(c.qts, HIF, desc);
    hold(c.qts, c.fd, BY_LINK, true);
    g_assert_cmphex(qtest_readl(c.qts, HIF), ==, 0);
    f1_write32(c.fd, F_QUEUE, 0x55555555);
    f1_write32(c.fd, F_BASE, buf);
    f1_write32(c.fd, F_AHB, 0x55555555);
    g_assert_cmphex(qtest_readl(c.qts, buf), ==, 0xaaaaaaaa);

    hold(c.qts, c.fd, BY_LINK, false);
    assert_runs(c.qts, 2);
    f1_write32(c.fd, F_QUEUE, 0x55555555);
    g_assert_cmphex(qtest_readl(c.qts, buf), ==, 0xaaaaaaaa);
    counting_chip_done(&c);
}

static void vm_stop_cont(QTestState *qts, bool run)
{
    qtest_qmp_assert_success(qts, run ? "{'execute': 'cont'}"
                                      : "{'execute': 'stop'}");
    qtest_qmp_eventwait(qts, run ? "RESUME" : "STOP");
}

static void test_hold_stop_cont(const void *accel)
{
    uint32_t boots = 1;
    Chip c;

    counting_chip(&c, accel, true, "");
    for (int by = BY_HIF; by < N_BY; by++) {
        hold(c.qts, c.fd, by, true);
        vm_stop_cont(c.qts, false);
        vm_stop_cont(c.qts, true);
        assert_stands_still(c.qts);

        /* let go while the VM is stopped: runs when the VM does */
        vm_stop_cont(c.qts, false);
        hold(c.qts, c.fd, by, false);
        assert_stands_still(c.qts);
        vm_stop_cont(c.qts, true);
        assert_runs(c.qts, ++boots);
    }
    counting_chip_done(&c);
}

static void hmp_ok(QTestState *qts, const char *cmd)
{
    g_autofree char *out = qtest_hmp(qts, "%s", cmd);

    g_assert_cmpstr(out, ==, "");
}

static void test_snapshot(const void *accel)
{
    const char *img = g_getenv("QTEST_QEMU_IMG");
    g_autofree char *disk = NULL, *cmd = NULL, *args = NULL;
    g_autoptr(GError) err = NULL;
    int fd, status;
    Chip c;

    if (!img) {
        g_test_skip("no QTEST_QEMU_IMG");
        return;
    }
    fd = g_file_open_tmp("atbm6461-snap-XXXXXX", &disk, &err);
    g_assert_no_error(err);
    close(fd);
    cmd = g_strdup_printf("%s create -q -f qcow2 %s 16M", img, disk);
    g_assert(g_spawn_command_line_sync(cmd, NULL, NULL, &status, &err));
    g_assert_cmpint(status, ==, 0);
    args = g_strdup_printf("-drive if=none,format=qcow2,file=%s", disk);
    /* without the link, which blocks a snapshot */
    counting_chip(&c, accel, false, args);

    hmp_ok(c.qts, "savevm running");
    for (int by = BY_HIF; by < BY_LINK; by++) {
        g_autofree char *save = g_strdup_printf("savevm held%d", by);
        g_autofree char *load = g_strdup_printf("loadvm held%d", by);
        uint32_t boots;

        hold(c.qts, c.fd, by, true);
        assert_stands_still(c.qts);
        boots = qtest_readl(c.qts, BOOTS);
        hmp_ok(c.qts, save);
        hold(c.qts, c.fd, by, false);
        assert_runs(c.qts, boots + 1);

        hmp_ok(c.qts, load);
        assert_stands_still(c.qts);
        g_assert_cmpuint(qtest_readl(c.qts, BOOTS), ==, boots);
        hold(c.qts, c.fd, by, false);
        assert_runs(c.qts, boots + 1);

        /* a running core's snapshot, loaded while the core is held */
        hold(c.qts, c.fd, by, true);
        hmp_ok(c.qts, "loadvm running");
        assert_runs(c.qts, 1);
        hmp_ok(c.qts, load);
        assert_stands_still(c.qts);
        hold(c.qts, c.fd, by, false);
        assert_runs(c.qts, boots + 1);
        hmp_ok(c.qts, "loadvm running");
        assert_runs(c.qts, 1);
    }
    counting_chip_done(&c);
    unlink(disk);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    qtest_add_func("/atbm6461-link/hif", test_link);
    qtest_add_func("/atbm6461-link/chip-reset", test_chip_reset);
    qtest_add_data_func("/atbm6461-link/pin-reset", "-accel tcg",
                        test_pin_reset);
    qtest_add_data_func("/atbm6461-link/hold", "-accel tcg", test_hold);
    qtest_add_data_func("/atbm6461-link/hold/icount",
                        "-accel tcg -icount shift=auto,sleep=on", test_hold);
    qtest_add_data_func("/atbm6461-link/hold/reset", "-accel tcg",
                        test_hold_reset);
    qtest_add_data_func("/atbm6461-link/hold/stop-cont", "-accel tcg",
                        test_hold_stop_cont);
    qtest_add_data_func("/atbm6461-link/hold/snapshot", "-accel tcg",
                        test_snapshot);
    return g_test_run();
}
