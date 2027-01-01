/*
 * QTest testcase for the ATBM6441 "Hera" machine's core being held,
 * restarted and reset
 *
 * A few instructions of the test's own are the bootloader, run under TCG:
 * they count their starts and then count up for as long as the core runs.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include <glib/gstdio.h>
#include "libqtest.h"
#include "qapi/error.h"
#include "qobject/qdict.h"
#include "qemu/bswap.h"
#include "qemu/sockets.h"
#include "hw/misc/atbm-hera-link.h"

#define SRAM            0x09000000
#define HIF             0x0ab00000
#define H_CONFIG        0x134
#define CFG_CPU_RESET   0x4000
#define H_INT_ENABLE    0x120
#define DESC_ARMED      0x20000
#define F_AHB           0x0c
#define F_QUEUE         0x08
#define F_BASE          0x10
#define SMU             0x16100000
#define SMU_CPU_CTRL    0x1000
#define CPU_CTRL_HOLD   0x100

#define FLASH_SIZE      (2 * 1024 * 1024)
#define BOOT1           0x1000          /* the code's place in the flash */
#define BOOT1_ADDR      0x00401000      /* and the uncached XIP window's */

/* the guest's words, in SRAM, which a system reset leaves alone */
#define BOOTS           (SRAM + 0)      /* times it started from the top */
#define COUNT           (SRAM + 4)      /* counts while the core runs */
#define SELF_HOLD       (SRAM + 8)      /* set: the guest holds itself */

static uint32_t nds_sethi(int rt, uint32_t imm20)
{
    return 0x23u << 25 | rt << 20 | imm20;
}

static uint32_t nds_movi(int rt, uint32_t imm)
{
    return 0x22u << 25 | rt << 20 | imm;
}

static uint32_t nds_addi(int rt, int ra, int imm)
{
    return 0x28u << 25 | rt << 20 | ra << 15 | imm;
}

/* lwi and swi: the offset counts words */
static uint32_t nds_lwi(int rt, int ra, int off)
{
    return 0x02u << 25 | rt << 20 | ra << 15 | off / 4;
}

static uint32_t nds_swi(int rt, int ra, int off)
{
    return 0x0au << 25 | rt << 20 | ra << 15 | off / 4;
}

/* beqz and j, backwards by @back instructions: the offsets count halfwords */
static uint32_t nds_beqz_back(int rt, int back)
{
    return 0x27u << 25 | rt << 20 | 2 << 16 | (-2 * back & 0xffff);
}

static uint32_t nds_j_back(int back)
{
    return 0x24u << 25 | (-2 * back & 0xffffff);
}

/* a flash whose bootloader counts, and holds itself when asked to */
static char *make_flash(bool valid)
{
    const uint32_t code[] = {
        nds_sethi(0, SRAM >> 12),
        nds_lwi(1, 0, BOOTS - SRAM),
        nds_addi(1, 1, 1),
        nds_swi(1, 0, BOOTS - SRAM),
        /* loop: */
        nds_lwi(1, 0, COUNT - SRAM),
        nds_addi(1, 1, 1),
        nds_swi(1, 0, COUNT - SRAM),
        nds_lwi(2, 0, SELF_HOLD - SRAM),
        nds_beqz_back(2, 4),
        nds_movi(3, 0),
        nds_swi(3, 0, SELF_HOLD - SRAM),
        nds_sethi(4, (SMU + SMU_CPU_CTRL) >> 12),
        nds_movi(5, CPU_CTRL_HOLD),
        nds_swi(5, 4, 0),
        nds_j_back(10),
    };
    g_autofree uint8_t *flash = g_malloc0(FLASH_SIZE);
    uint32_t sum = 0x12341234;
    g_autoptr(GError) err = NULL;
    char *path;
    int fd;

    /* boot_config */
    stl_le_p(flash, valid ? 0xab45 : 0);
    stl_le_p(flash + 8, BOOT1_ADDR);
    for (int i = 0; i < 32; i++) {
        sum += flash[i];
    }
    stl_le_p(flash + 32, sum);
    /* NDS32 instructions are big-endian */
    for (int i = 0; i < ARRAY_SIZE(code); i++) {
        stl_be_p(flash + BOOT1 + 4 * i, code[i]);
    }

    fd = g_file_open_tmp("atbm-hera-hold-XXXXXX", &path, &err);
    g_assert_no_error(err);
    g_assert_cmpint(write(fd, flash, FLASH_SIZE), ==, FLASH_SIZE);
    close(fd);
    return path;
}

/* the lines that hold the core: CPU_CTRL, the HIF and the camera SoC */
enum { BY_SMU, BY_HIF, BY_LINK, N_BY };

typedef struct {
    char *flash, *sock;
    QTestState *qts;
    int fd;                     /* the link, -1 without one */
} Chip;

static void msg_put(int fd, uint32_t type, uint32_t a, uint32_t b, uint32_t c)
{
    AtbmHeraLinkMsg m = {
        .type = cpu_to_le32(type), .a = cpu_to_le32(a),
        .b = cpu_to_le32(b), .c = cpu_to_le32(c),
    };

    g_assert_cmpint(write(fd, &m, sizeof(m)), ==, sizeof(m));
}

static uint32_t msg_get(int fd)
{
    AtbmHeraLinkMsg m;

    g_assert_cmpint(read(fd, &m, sizeof(m)), ==, sizeof(m));
    return le32_to_cpu(m.type);
}

/* returns once the chip has seen everything sent before */
static void link_sync(int fd)
{
    uint32_t type;
    uint8_t b[4];

    msg_put(fd, AHL_SDIO_READ, 1, 0, 4 | ATBM_HERA_LINK_INCR);
    do {
        type = msg_get(fd);
    } while (type != AHL_DATA);
    g_assert_cmpint(read(fd, b, 4), ==, 4);
}

static void hold(Chip *c, int by, bool on)
{
    switch (by) {
    case BY_SMU:
        qtest_writel(c->qts, SMU + SMU_CPU_CTRL, on ? CPU_CTRL_HOLD : 0);
        break;
    case BY_HIF:
        qtest_writel(c->qts, HIF + H_CONFIG, on ? CFG_CPU_RESET : 0);
        break;
    default:
        msg_put(c->fd, AHL_RESET, 0, 0, on);
        link_sync(c->fd);
        break;
    }
}

static void assert_stands_still(Chip *c)
{
    uint32_t count, boots;

    /* a hold from outside takes the core out of its loop a little later */
    g_usleep(20 * 1000);
    count = qtest_readl(c->qts, COUNT);
    boots = qtest_readl(c->qts, BOOTS);
    g_usleep(50 * 1000);
    g_assert_cmpuint(qtest_readl(c->qts, COUNT), ==, count);
    g_assert_cmpuint(qtest_readl(c->qts, BOOTS), ==, boots);
}

/* the core runs, and has started @boots times */
static void assert_runs(Chip *c, uint32_t boots)
{
    uint32_t count;
    int t;

    for (t = 0; t < 3000 && qtest_readl(c->qts, BOOTS) < boots; t++) {
        g_usleep(10 * 1000);
    }
    g_assert_cmpuint(qtest_readl(c->qts, BOOTS), ==, boots);
    count = qtest_readl(c->qts, COUNT);
    for (t = 0; t < 3000 && qtest_readl(c->qts, COUNT) == count; t++) {
        g_usleep(10 * 1000);
    }
    g_assert_cmpuint(qtest_readl(c->qts, COUNT), !=, count);
    g_assert_cmpuint(qtest_readl(c->qts, BOOTS), ==, boots);
}

static void chip_start(Chip *c, const char *accel, bool with_link,
                       const char *args)
{
    g_autofree char *link = NULL;

    c->flash = make_flash(true);
    c->sock = g_strdup_printf("%s.sock", c->flash);
    if (with_link) {
        link = g_strdup_printf("-chardev socket,id=hl,path=%s,server=on,"
                               "wait=off -global atbm-hera-link.chardev=hl",
                               c->sock);
    }
    c->qts = qtest_initf("-machine atbm-hera -cpu n9 %s "
                         "-drive if=mtd,format=raw,file=%s,snapshot=on %s %s",
                         accel, c->flash, link ?: "", args);
    c->fd = -1;
    if (with_link) {
        c->fd = unix_connect(c->sock, &error_abort);
        g_assert_cmpint(msg_get(c->fd), ==, AHL_HELLO);
        msg_put(c->fd, AHL_HELLO, 0, 0, ATBM_HERA_LINK_VERSION);
    }
    assert_runs(c, 1);
}

static void chip_done(Chip *c)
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

    chip_start(&c, accel, true, "");
    for (int i = 0; i < 21; i++) {
        hold(&c, i % N_BY, true);
        assert_stands_still(&c);
        hold(&c, i % N_BY, false);
        assert_runs(&c, ++boots);
    }

    /* one line let go while another holds: still held */
    hold(&c, BY_HIF, true);
    hold(&c, BY_SMU, true);
    hold(&c, BY_HIF, false);
    assert_stands_still(&c);
    hold(&c, BY_SMU, false);
    assert_runs(&c, ++boots);

    /* the core writes its own hold */
    qtest_writel(c.qts, SELF_HOLD, 1);
    for (int t = 0; t < 3000 && qtest_readl(c.qts, SELF_HOLD); t++) {
        g_usleep(10 * 1000);
    }
    assert_stands_still(&c);
    g_assert_cmphex(qtest_readl(c.qts, SMU + SMU_CPU_CTRL), ==, CPU_CTRL_HOLD);
    hold(&c, BY_SMU, false);
    assert_runs(&c, ++boots);
    chip_done(&c);
}

static void system_reset(QTestState *qts)
{
    qtest_qmp_assert_success(qts, "{'execute': 'system_reset'}");
    qtest_qmp_eventwait(qts, "RESET");
}

/* A system reset takes the chip's own holds away, not the camera SoC's */
static void test_reset(const void *accel)
{
    uint32_t boots = 1;
    Chip c;

    chip_start(&c, accel, true, "");
    for (int i = 0; i < 5; i++) {
        system_reset(c.qts);
        assert_runs(&c, ++boots);
    }
    for (int by = BY_SMU; by < BY_LINK; by++) {
        hold(&c, by, true);
        system_reset(c.qts);
        assert_runs(&c, ++boots);
    }

    hold(&c, BY_LINK, true);
    for (int i = 0; i < 10; i++) {
        /* with and without a hold of the chip's own on top */
        if (i & 1) {
            hold(&c, i & 2 ? BY_HIF : BY_SMU, true);
        }
        system_reset(c.qts);
        assert_stands_still(&c);
    }
    g_assert_cmpuint(qtest_readl(c.qts, BOOTS), ==, boots);
    hold(&c, BY_LINK, false);
    assert_runs(&c, ++boots);

    /* the SoC powers the chip up with its reset pin held */
    hold(&c, BY_LINK, true);
    msg_put(c.fd, AHL_POWER, 0, 0, 0);
    msg_put(c.fd, AHL_POWER, 0, 0, 1);
    qtest_qmp_eventwait(c.qts, "RESET");
    assert_stands_still(&c);
    g_assert_cmpuint(qtest_readl(c.qts, BOOTS), ==, boots);
    hold(&c, BY_LINK, false);
    assert_runs(&c, ++boots);
    chip_done(&c);
}

/* the host writes a word into function 1 */
static void host_write(int fd, uint32_t reg, uint32_t val)
{
    uint32_t data = cpu_to_le32(val);

    msg_put(fd, AHL_SDIO_WRITE, 1, reg, 4 | ATBM_HERA_LINK_INCR);
    g_assert_cmpint(write(fd, &data, 4), ==, 4);
    while (msg_get(fd) != AHL_ACK) {
    }
}

/*
 * The camera SoC's reset pin resets the chip's devices: what the last run
 * armed takes no more of the host's writes, during the hold or after it
 */
static void test_pin_reset(const void *accel)
{
    const uint32_t buf = SRAM + 0x1000;
    Chip c;

    chip_start(&c, accel, true, "");
    qtest_writel(c.qts, HIF + H_INT_ENABLE, 0xf);
    qtest_writel(c.qts, HIF, DESC_ARMED | 0x1000);
    host_write(c.fd, F_QUEUE, 0xaaaaaaaa);
    g_assert_cmphex(qtest_readl(c.qts, buf), ==, 0xaaaaaaaa);

    qtest_writel(c.qts, HIF, DESC_ARMED | 0x1000);
    hold(&c, BY_LINK, true);
    g_assert_cmphex(qtest_readl(c.qts, HIF), ==, 0);
    g_assert_cmphex(qtest_readl(c.qts, HIF + H_INT_ENABLE), ==, 0);
    host_write(c.fd, F_QUEUE, 0x55555555);
    host_write(c.fd, F_BASE, buf);
    host_write(c.fd, F_AHB, 0x55555555);
    g_assert_cmphex(qtest_readl(c.qts, buf), ==, 0xaaaaaaaa);

    hold(&c, BY_LINK, false);
    assert_runs(&c, 2);
    host_write(c.fd, F_QUEUE, 0x55555555);
    g_assert_cmphex(qtest_readl(c.qts, buf), ==, 0xaaaaaaaa);
    chip_done(&c);
}

static void vm_stop_cont(QTestState *qts, bool run)
{
    qtest_qmp_assert_success(qts, run ? "{'execute': 'cont'}"
                                      : "{'execute': 'stop'}");
    qtest_qmp_eventwait(qts, run ? "RESUME" : "STOP");
}

static void test_stop_cont(const void *accel)
{
    uint32_t boots = 1;
    Chip c;

    chip_start(&c, accel, true, "");
    for (int by = BY_SMU; by < N_BY; by++) {
        hold(&c, by, true);
        vm_stop_cont(c.qts, false);
        vm_stop_cont(c.qts, true);
        assert_stands_still(&c);

        /* let go while the VM is stopped: runs when the VM does */
        vm_stop_cont(c.qts, false);
        hold(&c, by, false);
        assert_stands_still(&c);
        vm_stop_cont(c.qts, true);
        assert_runs(&c, ++boots);
    }
    chip_done(&c);
}

/* a ROM that refuses the flash leaves the core stopped */
static void test_rom_stopped(const void *accel)
{
    g_autofree char *flash = make_flash(false);
    g_autofree char *before = NULL, *after = NULL;
    QTestState *qts;

    qts = qtest_initf("-machine atbm-hera -cpu n9 %s -S "
                      "-drive if=mtd,format=raw,file=%s,snapshot=on",
                      (const char *)accel, flash);
    before = qtest_hmp(qts, "info registers");
    vm_stop_cont(qts, true);
    g_usleep(100 * 1000);
    after = qtest_hmp(qts, "info registers");
    g_assert_cmpstr(before, ==, after);
    system_reset(qts);
    g_usleep(100 * 1000);
    g_free(after);
    after = qtest_hmp(qts, "info registers");
    g_assert_cmpstr(before, ==, after);
    qtest_quit(qts);
    unlink(flash);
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
    uint32_t boots;
    int fd, status;
    Chip c;

    if (!img) {
        g_test_skip("no QTEST_QEMU_IMG");
        return;
    }
    fd = g_file_open_tmp("atbm-hera-snap-XXXXXX", &disk, &err);
    g_assert_no_error(err);
    close(fd);
    cmd = g_strdup_printf("%s create -q -f qcow2 %s 16M", img, disk);
    g_assert(g_spawn_command_line_sync(cmd, NULL, NULL, &status, &err));
    g_assert_cmpint(status, ==, 0);
    args = g_strdup_printf("-drive if=none,format=qcow2,file=%s", disk);
    chip_start(&c, accel, false, args);

    /* of a running core: it goes on where it was */
    hmp_ok(c.qts, "savevm running");
    hmp_ok(c.qts, "loadvm running");
    assert_runs(&c, 1);

    boots = 1;
    for (int by = BY_SMU; by < BY_LINK; by++) {
        g_autofree char *save = g_strdup_printf("savevm held%d", by);
        g_autofree char *load = g_strdup_printf("loadvm held%d", by);

        hold(&c, by, true);
        assert_stands_still(&c);
        hmp_ok(c.qts, save);
        hold(&c, by, false);
        assert_runs(&c, boots + 1);

        hmp_ok(c.qts, load);
        assert_stands_still(&c);
        g_assert_cmpuint(qtest_readl(c.qts, BOOTS), ==, boots);
        hold(&c, by, false);
        assert_runs(&c, ++boots);

        /* a running core's snapshot, loaded while the core is held */
        hold(&c, by, true);
        hmp_ok(c.qts, "loadvm running");
        assert_runs(&c, 1);
        hmp_ok(c.qts, load);
        assert_stands_still(&c);
        hold(&c, by, false);
        assert_runs(&c, boots);
    }
    chip_done(&c);
    unlink(disk);
}

int main(int argc, char **argv)
{
    static const char * const accels[][2] = {
        { "", "-accel tcg" },
        { "/icount", "-accel tcg -icount shift=auto,sleep=on" },
    };
    static const struct {
        const char *name;
        void (*fn)(const void *data);
    } tests[] = {
        { "hold", test_hold },
        { "reset", test_reset },
        { "pin-reset", test_pin_reset },
        { "stop-cont", test_stop_cont },
        { "rom-stopped", test_rom_stopped },
        { "snapshot", test_snapshot },
    };

    g_test_init(&argc, &argv, NULL);

    for (int a = 0; a < ARRAY_SIZE(accels); a++) {
        for (int i = 0; i < ARRAY_SIZE(tests); i++) {
            g_autofree char *path =
                g_strdup_printf("atbm-hera-hold/%s%s", tests[i].name,
                                accels[a][0]);

            qtest_add_data_func(path, accels[a][1], tests[i].fn);
        }
    }
    return g_test_run();
}
