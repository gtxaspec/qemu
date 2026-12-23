/*
 * Ingenic NNA: the T40's, T41's and A1's neural network accelerator
 *
 * The CPU drives it with MXU3's six NN instructions (NNRWR, NNRRD, NNDWR,
 * NNDRD, NNMAC, NNCMD) and feeds it through its own DMA, the NNDMA, which
 * copies between DDR and the ORAM. Its 2048 64-bit descriptors fill the
 * first 16 KiB of the window at 0x12500000:
 *   bits 31:6   DDR address
 *   bits 5:1    (bytes / 64 - 1) bits 16:12
 *   bit 0       another descriptor follows
 *   bits 63:52  (bytes / 64 - 1) bits 11:0
 *   bits 51:32  ORAM address - 0x12600000, in 64-byte units
 * A T40XP and an A1N keep only bits 2:1 of the length's high part and bits
 * 45:32 of the ORAM address ("desc-mask"). The ORAM address is the offset
 * into the SRAM the L2 shares (ingenic-xburst2-sram), the L2's share
 * included, where on silicon a write lands in the L2's own lines.
 * Its channels are at +0x8000: +0x0, +0x4 and +0x8 copy DDR to ORAM, +0x10
 * and +0x14 ORAM to DDR (+0xc does nothing), on a T41NQ and a T40XP alike.
 * Writing one sets the index of its first descriptor in bits 10:0, and
 * bit 31 starts it; reading one gives the index after the last descriptor
 * done in bits 10:0 and minus the 64-byte units copied in bits 24:11. The
 * CPU waits for channel n with RDHWR $8 + n (+0x10 and +0x14 are $11 and
 * $12), which stalls until the channel is done and reads 0: the copies
 * finish at once here.
 *
 * The NN instructions drive a convolution engine (registers 0x20-0x5f as
 * NNRWR numbers them, the same map as the T32's TNNA), all of it a
 * T41NQ's, layer for layer, on the instructions Ingenic's
 * personvehiclepetDet sample runs, on those Venus 0.1.2.5 runs for a
 * YOLOv5s (msf_mode 0 and 2, a tap mask with a gap, the sums read back),
 * and on those Uranus (Magik 3.1.7) runs for one (NNMAC's bit 1):
 *   NNDWR 0x00/0x02/0x04/0x07 fill the four 64-byte quarters of a 256-byte
 *     W entry at WR_WADDR (0x5c), 0x07 then moves it on. A weight of wbit
 *     bits is wbit/2 slices of 2 bits, slice s in entry s of its group, an
 *     entry [32 oc][32 ic x 2 bits, LSB first]. msf_mode (0x46) sets how
 *     a slice s counts: 0 s, 1 2s + 1, 2 s - 2, 3 2s - 3; 0x28 which slices
 *     take that offset: none (0 or 1), the top one (2), all (3). So the
 *     weight is w, or 2w with bit 0 of msf_mode, plus the offsets: Venus's
 *     YOLO layers run 2 with 0x28 at 2 (w - 2^(wbit-1)), Ingenic's sample 3
 *     with 3 (2w - (2^wbit-1)); a T41NQ measures every pairing.
 *   NNDWR 0x40 fills BT at BTR_WADDR (0x5e): per 32 oc, B[32] then T[32].
 *   NNDWR 0x20/0x21 write F through ports 0 and 1 into 1024 lines of 4
 *     pixels by 32 channels, kept as 2-bit slices, ifbit / 2 to a feature:
 *     slice k is 0x37 / 4 * k lines on. 0x55 is the data's layout, 2 <<
 *     0x55 bits a channel, so 128 bytes are 4 lines of 2-bit data, 2 of
 *     4-bit, 1 of 8-bit or half of one of 16-bit. Those 128 bytes are two
 *     NNDWRs through either port: they go where the first one's port was, a
 *     0x50 or NNCMD 0x60 between them being for the next, and are written
 *     with the second (2-bit data with each). 0x50 and 0x51 set the ports'
 *     lines, each alone, and leave the WFCW programs' positions, which step
 *     them after every 1 << 0x5b lines (as NNCMD 0x60 found it; venus:
 *     stride - 1), those being lines L, L + 1...; 3 is 8 lines, the second
 *     4 over the first, or half a line of 16-bit data. (A T41LQ's, on 2500
 *     random programs of all widths.)
 *     The WFCW rules are a T41LQ's too: 8 words a port (0x58 the write
 *     index, 0x59 the data, 0-7 port 0's), 0x5a the number each runs, in 3
 *     bits, so 0 runs all 8: what earlier programs left there counts, its
 *     bit 10 included (issue 23). A word is a step (bits 9:0, signed), bit 10
 *     (invert each value's top bit) and a count (14:11); count 0 is a jump,
 *     its step taken with the one before, 15 starts a loop up to word
 *     10:8 (0: 8), bits 7:0 more passes. There is one loop at a time.
 *     NNCMD 0x60 starts the programs over and takes leading jumps; NNCMD 0
 *     keeps the words but makes every count 1. Until the next 0x60 after a
 *     write to 0x59 or a NNCMD 0, or with 5 jumps or LC words in a row (one,
 *     if it comes after the first line of two: 2- and 4-bit data), both
 *     ports repeat the steps of their last 128 bytes for ever.
 *   NNMAC: 8 pixels (2 rows of 4 with 0x38 bit 4) x the taps of 0x3e (bit
 *     row * 3 + column a kernel position; their W groups follow in snake
 *     order: row 1 reversed) x 0x3c + 1 planes of 32 input
 *     channels; pixel (r, c) tap (ky, kx) reads the pixel
 *     word + (r * Sy + ky) * 0x39 + c * Sx + kx + plane * 0x37 * ifbit /
 *     2, 4 pixels to a line (a T41LQ's, 1900 random MACs), or pad (0x2f) when
 *     MACTL_FP_X/Y (0x2b/0x29) put it outside FP_W/H (0x2e/0x2c). Bit 0 of
 *     the immediate moves the W read pointer past what it used; 0x30 sets
 *     that pointer and 0x34 steps it on from its last start. Bit 1 takes
 *     the planes from 0x3d, and without bit 0 sends the pointer back to
 *     that start, as bit 2 does on a T40. Uranus also sets fields above
 *     bit 8 of 0x3e and issues MACs with no tap bit: those add nothing
 *     here, and the sums come out as Ingenic's PC executor has them.
 *   NNCMD bits 0-3: CPOC, CLROC, RDBT (BT at 0x42, which steps 4), QSUM:
 *     (sum << {1, 5, 10, 1}[0x43]) + B, in 32 bits that wrap, divided by
 *     T's low 26 bits, plus
 *     half the range, clamped to obits (2 * 0x44 + 2). The shift counts
 *     the sum in half weights, as msf_mode 1 and 3 keep it: in modes 0 and
 *     2 it is one more, while NNDRD reads the sum as it is. The 8 pixels
 *     come out in the order of 0x48's and 0x49's nibbles, lowest first: the
 *     pixel each place takes (Venus 0.1.2.5 sets 0x5410, 0x7632 for 8-bit
 *     outputs with no table and reads rows 0 and 1 in turn, 2 pixels a
 *     time; its ReLU6 YOLOv5n's heads are a T41NQ's with it). Bits 7:5 move
 *     the tile: 5 down a MAC's rows, 7 back, 6 back and right a block.
 *   NNDRD 0x20 reads the QSUM output, 0x00-0x0f the copied sums.
 * The T40's engine ("t40") is the same instructions on other rules, each a
 * T40XP's on every layer of Ingenic's yolov5s sample and on streams of our
 * own:
 *   W: 256 entries per kernel tap, the pointers wrapping there; 0x40 sets
 *     the write entry. NNMAC bit 0 moves the read pointer on, bit 2
 *     without it sends it back to the base (0x30), and NNCMD's "back"
 *     (bits 7:5 = 7) makes the pointer the base. 0x32 does nothing.
 *   F: 0x57 sets the write line; NNDWR 0x20-0x2f write a line's first 64
 *     bytes, and with bit 3 its second, then step the line by the signed
 *     0x50 + (imm & 3), into the same 2-bit slices.
 *   NNMAC: 4 pixels in a row, taps in raster order, the planes of 0x3d
 *     with bit 2 (else 0x3c); the tile moves a row (or 4 pixels across).
 *   NNDRD 0x00-0x07 (and 0x08-0x0f again) read the 128 sums. The CPU
 *     quantizes them; QSUM is not used.
 * Not modelled yet: on the T40, data other than 8 bits and what QSUM and
 * the register reads do; on both, 2- and 16-bit outputs, features of more
 * than 8 bits from 8-bit data (0x55 = 2), bit 3 of an output order nibble
 * (0x48, 0x49) and whether the order also holds for the sums NNDRD 0x00-0x0f
 * read, the hang of a T41 when a single NNDWR 0x20 goes with
 * 0x5a = 0, the junk the sums read as after two CPOCs in a row, what the
 * WFCW words hold at power-on (0 here), what the registers read back beyond
 * what was written to them, and the output a NNDRD reads before any QSUM
 * (the previous contents).
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qapi/error.h"
#include "hw/core/qdev-properties.h"
#include "hw/misc/ingenic-nna.h"
#include "migration/vmstate.h"
#include "system/address-spaces.h"
#include "trace.h"

#define NNDMA_REGS          0x8000
#define NNDMA_DESCS         2048
#define NNDMA_START         BIT(31)

#define NN_LINE             128
#define NN_LINES            (INGENIC_NNA_FRAM / NN_LINE)

#define NN_WFCW_LC          0xf     /* a WFCW word's count that means loop */
#define NN_WFCW_CHAIN       5       /* jump and LC words that stop the ports */
#define NN_V4_SLOTS         1024    /* what version 4 unrolled a program to */

/* the register values NNCMD 0 sets; the rest are 0 */
static const struct {
    uint8_t reg;
    uint16_t value;
} nn_reset[] = {
    { 0x20, 1 }, { 0x23, 1 }, { 0x29, 0xfff }, { 0x2b, 0xfff },
    { 0x2c, 0x7ff }, { 0x2e, 0x7ff }, { 0x33, 1 }, { 0x37, 0x50 },
    { 0x38, 0x12 }, { 0x39, 0x14 }, { 0x3e, 0x1ff }, { 0x3f, 0xff },
    { 0x48, 0x3210 }, { 0x49, 0x7654 },
};

/* the bits each register keeps; 0 = all */
static const uint16_t nn_mask[INGENIC_NNA_REGS] = {
    [0x20] = 0x1, [0x21] = 0x3, [0x23] = 0xf, [0x28] = 0x3, [0x29] = 0xfff,
    [0x2a] = 0xff, [0x2b] = 0xfff, [0x2c] = 0x7ff, [0x2d] = 0xffff,
    [0x2e] = 0x7ff, [0x2f] = 0xfff, [0x30] = 0xffff, [0x31] = 0xffff,
    [0x32] = 0x1ff, [0x33] = 0x1, [0x34] = 0x1ff, [0x37] = 0x1fc,
    [0x38] = 0x13, [0x39] = 0x3c, [0x3a] = 0x11, [0x3b] = 0xff, [0x3c] = 0xf,
    [0x3d] = 0xf, [0x3e] = 0x1ff, [0x3f] = 0xff, [0x42] = 0xff, [0x43] = 0x3,
    [0x44] = 0x7, [0x45] = 0xf, [0x46] = 0x3, [0x47] = 0x1f, [0x48] = 0xffff,
    [0x49] = 0xffff, [0x50] = 0x3ff, [0x51] = 0x3ff, [0x52] = 0x3ff,
    [0x53] = 0x3ff, [0x54] = 0x3, [0x55] = 0x3, [0x58] = 0xf, [0x59] = 0x7fff,
    [0x5a] = 0x77, [0x5b] = 0x3, [0x5c] = 0xffff, [0x5e] = 0xff,
};

/* W tap group g is kernel position nn_snake[g] (row, column) */
static const uint8_t nn_snake[9][2] = {
    { 0, 0 }, { 0, 1 }, { 0, 2 }, { 1, 2 }, { 1, 1 }, { 1, 0 },
    { 2, 0 }, { 2, 1 }, { 2, 2 },
};

static const uint8_t nn_qshift[4] = { 1, 5, 10, 1 };

#define NN_WRAM_T41         (72 * KiB)  /* 288 entries; writes past them wrap */

/* ingenic_nna_op's op: MXU3_NN_* in target/mips/cpu.h */
enum { NN_RWR, NN_RRD, NN_DWR, NN_DRD, NN_MAC, NN_CMD };

static int nn_sreg12(IngenicNnaState *s, unsigned r)
{
    return sextract32(s->reg[r], 0, 12);
}

static unsigned nn_wbit(IngenicNnaState *s)
{
    return extract32(s->reg[0x3b], 3, 3) + 2;
}

static unsigned nn_ifbit(IngenicNnaState *s)
{
    return extract32(s->reg[0x3b], 0, 3) * 2 + 2;
}

static unsigned nn_vec(IngenicNnaState *s)
{
    return 8 << s->reg[0x55];
}

static unsigned nn_ntaps(IngenicNnaState *s)
{
    return ctpop32(s->reg[0x3e] & 0x1ff);
}

/* W entries the RAM holds: a T40's 256 per kernel tap, a T41NQ's 288 */
static uint32_t nn_wcap(IngenicNnaState *s)
{
    return s->t40 ? 256 * MAX(nn_ntaps(s), 1) : NN_WRAM_T41 / 256;
}

/* the WFCW word port p is at */
static uint16_t nn_wfcw(IngenicNnaState *s, unsigned p)
{
    return s->wfcw[8 * p + s->port_pc[p]];
}

static void nn_wfcw_step(IngenicNnaState *s, unsigned p)
{
    s->port_line[p] = (s->port_line[p] + sextract32(nn_wfcw(s, p), 0, 10)) %
                      NN_LINES;
}

/* word numbers are 3 bits: a length or a loop end of 0 is met after 8 */
static void nn_wfcw_next(IngenicNnaState *s, unsigned p)
{
    s->port_pc[p] = (s->port_pc[p] + 1) % 8;
    if (s->loop_left[p] && s->port_pc[p] == s->loop_end[p]) {
        s->loop_left[p]--;
        s->port_pc[p] = s->loop_start[p];
    }
    if (s->port_pc[p] == extract32(s->reg[0x5a], 4 * p, 3)) {
        s->port_pc[p] = 0;
    }
}

/* go past a jump or LC word */
static void nn_wfcw_pass(IngenicNnaState *s, unsigned p)
{
    uint16_t w = nn_wfcw(s, p);

    nn_wfcw_next(s, p);
    if (extract32(w, 11, 4) == NN_WFCW_LC) {
        /* after the step on, which an older loop may have sent back */
        s->loop_start[p] = s->port_pc[p];
        s->loop_end[p] = extract32(w, 8, 3);
        s->loop_left[p] = extract32(w, 0, 8);
    }
}

/*
 * Take the jump and LC words up to the next that counts writes: 4 at most,
 * and with @follow false (after an odd NNDWR) none. More stop both ports.
 */
static void nn_wfcw_fetch(IngenicNnaState *s, unsigned p, bool follow)
{
    for (unsigned i = 0; ; i++) {
        unsigned ctrl = extract32(nn_wfcw(s, p), 11, 4);

        s->port_limit[p] = ctrl;
        if (i == NN_WFCW_CHAIN) {
            break;
        }
        if (ctrl && ctrl != NN_WFCW_LC) {
            return;
        }
        if (!follow) {
            break;
        }
        if (!ctrl) {
            nn_wfcw_step(s, p);
        }
        nn_wfcw_pass(s, p);
    }
    s->wfcw_stuck = true;
}

/* both ports' programs to word 0; the lines stay */
static void nn_wfcw_rewind(IngenicNnaState *s)
{
    memset(s->port_pc, 0, sizeof(s->port_pc));
    memset(s->port_count, 0, sizeof(s->port_count));
    memset(s->loop_left, 0, sizeof(s->loop_left));
    s->wfcw_stuck = s->stuck_logged = false;
}

static void nn_reset_engine(IngenicNnaState *s)
{
    memset(s->reg, 0, sizeof(s->reg));
    for (int i = 0; i < ARRAY_SIZE(nn_reset); i++) {
        s->reg[nn_reset[i].reg] = nn_reset[i].value;
    }
    s->wfcw_ptr = s->wr_w = s->bt_w = s->wr_r = s->wr_base = s->fline = 0;
    memset(s->port_line, 0, sizeof(s->port_line));
    memset(s->port_half, 0, sizeof(s->port_half));
    s->pair_open = false;
    nn_wfcw_rewind(s);
    s->wfcw_stuck = true;       /* until NNCMD 0x60 */
    for (int i = 0; i < ARRAY_SIZE(s->wfcw); i++) {
        s->wfcw[i] = (s->wfcw[i] & 0x7ff) | 0x800;  /* count 1, step kept */
    }
    s->port_limit[0] = s->port_limit[1] = 1;
    memset(s->sums, 0, sizeof(s->sums));
    memset(s->ocb, 0, sizeof(s->ocb));
    s->bt_valid = false;
    s->out_len = s->out_rd = 0;
}

/*
 * The F RAM keeps 2-bit slices of each channel of each pixel: a line holds
 * 4 pixels x 32 channels, and slice k of a feature is on the line 0x37 / 4 *
 * k further on, over whatever was there. A read gathers as many slices as
 * its own width asks for, ifbit / 2: 8-bit data read as 4-bit gives the low
 * 4 bits of each channel, and 4-bit data read as 8-bit the 4 bits with
 * whatever the upper slices' lines hold. 0x55 has no part in reads.
 */
static uint8_t *nn_fcell(IngenicNnaState *s, int64_t line, unsigned slice,
                         unsigned px, unsigned ch)
{
    line = (line + slice * (s->reg[0x37] / 4)) % NN_LINES;
    if (line < 0) {
        line += NN_LINES;
    }
    return &s->fram[line * NN_LINE + px * 32 + ch];
}

/*
 * Write @n bytes from byte @o of a line on; not negative, @only is the one
 * slice to write. 0x55 says how wide a channel is in them, 2 << 0x55 bits, 32
 * channels a pixel. 2- and 4-bit channels are kept whole whatever ifbit is, of
 * wider ones ifbit bits.
 */
static void nn_fput(IngenicNnaState *s, int64_t line, unsigned o,
                    const uint8_t *data, unsigned n, bool invert, int only)
{
    unsigned wide = s->t40 ? 2 : s->reg[0x55], bits = 2 << wide;
    unsigned slices = s->t40 ? 4 : wide < 2 ? 1 << wide :
                      MIN(nn_ifbit(s), bits) / 2;

    for (unsigned c = 0; c < n * 8 / bits; c++) {
        unsigned at = o * 8 / bits + c, b = c * bits;
        unsigned v = wide == 3 ? lduw_le_p(&data[b / 8]) :
                                 data[b / 8] >> (b % 8);

        v ^= invert << (2 * slices - 1);
        for (unsigned k = 0; k < slices; k++) {
            if (only < 0 || k == only) {
                *nn_fcell(s, line, k, at / 32, at % 32) = v >> (2 * k) & 3;
            }
        }
    }
}

/* port p's next line; @last: the last or only one of a pair */
static uint32_t nn_fline(IngenicNnaState *s, unsigned p, bool last)
{
    /* 1, 2, 4 or 8 lines to a step, the 8 on 4 lines or a 16-bit half */
    unsigned group = s->wfcw_group == 3 && s->reg[0x55] == 3 ? 0 :
                     s->wfcw_group;
    uint32_t line = (s->port_line[p] + s->port_phase[p] % 4) % NN_LINES;

    if (++s->port_phase[p] >> group) {
        unsigned limit = s->port_limit[p];
        bool up = s->port_count[p] + 1 >= limit;

        s->port_phase[p] = 0;
        nn_wfcw_step(s, p);
        if (!s->wfcw_stuck) {
            s->port_count[p] = up ? 0 : s->port_count[p] + 1;
            if (up) {
                nn_wfcw_next(s, p);
                nn_wfcw_fetch(s, p, last);
            }
        } else if (!last && up && limit && limit != NN_WFCW_LC) {
            nn_wfcw_next(s, p);     /* for the pair's second line alone */
        }
    }
    return line;
}

/* The lines port p's next 128 bytes go to, and its program past them */
static void nn_fpair(IngenicNnaState *s, unsigned p)
{
    uint16_t w = nn_wfcw(s, p);
    bool stuck = s->wfcw_stuck;
    uint32_t pc = s->port_pc[p], count = s->port_count[p];
    uint32_t phase = s->port_phase[p], left = s->loop_left[p];

    if (stuck && !s->stuck_logged) {
        s->stuck_logged = true;
        qemu_log_mask(LOG_GUEST_ERROR, "ingenic-nna: port %u writes F with "
                      "WFCW words changed since NNCMD 0x60, or too many jumps "
                      "in a row: it stays on word %u (0x%x)\n", p,
                      s->port_pc[p], w);
    }
    s->pair_invert = extract32(w, 10, 1);
    s->pair_half = s->port_half[p];
    s->port_half[p] = s->reg[0x55] == 3 && s->wfcw_group != 3 &&
                      !s->port_half[p];
    if (s->port_half[p]) {
        s->pair_line[0] = (s->port_line[p] + s->port_phase[p] % 4) % NN_LINES;
    } else if (s->reg[0x55] > 1) {
        s->pair_line[0] = nn_fline(s, p, true);
    } else {
        s->pair_line[0] = nn_fline(s, p, false);
        s->pair_line[1] = nn_fline(s, p, true);
    }
    if (stuck) {
        s->port_half[p] = s->pair_half;
        s->port_pc[p] = pc;
        s->port_count[p] = count;
        s->port_phase[p] = phase;
        s->loop_left[p] = left;
    }
}

/*
 * F takes 128 bytes at a time, in two NNDWRs through either port: they go
 * where the first one's port was, which moves on at once, and are written
 * with the second. 2-bit data makes two lines of each NNDWR.
 */
static void nn_fwrite(IngenicNnaState *s, unsigned p, const uint8_t *data)
{
    unsigned wide = s->reg[0x55], o = s->pair_half * 128;

    if (!wide) {
        nn_fpair(s, p);
        nn_fput(s, s->pair_line[0], 0, data, 32, s->pair_invert, 0);
        nn_fput(s, s->pair_line[1], 0, data + 32, 32, s->pair_invert, 0);
        return;
    }
    if (!s->pair_open) {
        if (wide == 2 && nn_ifbit(s) > 8) {
            qemu_log_mask(LOG_GUEST_ERROR, "ingenic-nna: %u-bit features "
                          "written as 8-bit ones: only 8 bits are kept\n",
                          nn_ifbit(s));
        }
        nn_fpair(s, p);
        memcpy(s->pair_data, data, 64);
        s->pair_open = s->pair_held = true;
        return;
    }
    s->pair_open = false;
    if (wide > 1) {
        if (s->pair_held) {
            nn_fput(s, s->pair_line[0], o, s->pair_data, 64, s->pair_invert,
                    -1);
        }
        nn_fput(s, s->pair_line[0], o + 64, data, 64, s->pair_invert, -1);
        return;
    }
    /* two lines: where they meet, a higher slice stays */
    for (int k = 0; k < 2; k++) {
        if (s->pair_held) {
            nn_fput(s, s->pair_line[0], 0, s->pair_data, 64, s->pair_invert, k);
        }
        nn_fput(s, s->pair_line[1], 0, data, 64, s->pair_invert, k);
    }
}

/* the 32 input channels of pixel address px: 4 pixels to a line */
static void nn_fpixel(IngenicNnaState *s, int64_t px, int f[32])
{
    unsigned bits = nn_ifbit(s);

    for (unsigned ch = 0; ch < 32; ch++) {
        f[ch] = 0;
        for (unsigned k = 0; k < bits / 2; k++) {
            f[ch] |= *nn_fcell(s, px >> 2, k, px & 3, ch) << (2 * k);
        }
    }
}

/* What msf_mode (0x46) adds to each 2-bit slice of a T41 weight 0x28 picks */
static const int8_t nn_slice_off[4] = { 0, 1, -2, -3 };

/*
 * Weff[oc][ic] of the tap group starting at W entry e. A T41's: w, or 2w
 * with bit 0 of msf_mode (0x46), plus msf_mode's slice offset times the
 * place of each slice 0x28 picks (2: the top one, 3: all). A T40's, by
 * msf_mode alone: 0 w, 1 2w, 2 w - 2^(wbit-1), 3 2w - (2^wbit - 1).
 */
static void nn_wgroup(IngenicNnaState *s, uint32_t e, int w[32][32])
{
    unsigned wbit = nn_wbit(s), sl = wbit / 2, msf = s->reg[0x46] & 3;
    unsigned pick = s->reg[0x28] & 3;
    uint32_t cap = nn_wcap(s);
    /* the places of the slices 0x28 picks: all of them sum to (2^wbit-1)/3 */
    int places = pick == 3 ? ((1 << wbit) - 1) / 3 :
                 pick == 2 ? 1 << (wbit - 2) : 0;
    int off = nn_slice_off[msf] * places;

    for (unsigned oc = 0; oc < 32; oc++) {
        for (unsigned ic = 0; ic < 32; ic++) {
            int v = 0;

            for (unsigned k = 0; k < sl; k++) {
                uint32_t o = ((e + k) % cap) * 256 + oc * 8 + ic / 4;

                v |= (s->wram[o] >> (2 * (ic % 4)) & 3) << (2 * k);
            }
            if (!s->t40) {
                w[oc][ic] = (msf & 1 ? 2 : 1) * v + off;
                continue;
            }
            switch (msf) {
            case 0:
                w[oc][ic] = v;
                break;
            case 1:
                w[oc][ic] = 2 * v;
                break;
            case 2:
                w[oc][ic] = v - (1 << (wbit - 1));
                break;
            default:
                w[oc][ic] = 2 * v - ((1 << wbit) - 1);
                break;
            }
        }
    }
}

/*
 * The T40's MAC: 4 pixels in a row, taps in raster order, the planes of
 * 0x3d with bit 2 (else 0x3c), and bit 2 without bit 0 sending the W
 * pointer back to its base
 */
static void nn_mac_t40(IngenicNnaState *s, unsigned imm, int32_t word)
{
    unsigned taps[9], ntaps = 0;
    unsigned sx = s->reg[0x3a] & 1 ? 2 : 1;
    unsigned planes = s->reg[imm & 4 ? 0x3d : 0x3c] + 1, sl = nn_wbit(s) / 2;
    int fx = nn_sreg12(s, 0x2b), fy = nn_sreg12(s, 0x29);
    int fw = s->reg[0x2e], fh = s->reg[0x2c];
    int pad = s->reg[0x2f] & ((1 << nn_ifbit(s)) - 1);
    int64_t pl_px = s->reg[0x37] * nn_vec(s) / 8;
    int w[32][32], f[32];

    for (unsigned t = 0; t < 9; t++) {
        if (s->reg[0x3e] & BIT(t)) {
            taps[ntaps++] = t;
        }
    }
    for (unsigned i = 0; i < ntaps; i++) {
        unsigned ky = taps[i] / 3, kx = taps[i] % 3;

        for (unsigned k = 0; k < planes; k++) {
            nn_wgroup(s, s->wr_r + (k * ntaps + i) * sl, w);
            for (unsigned p = 0; p < 4; p++) {
                int x = fx + p * sx + kx, y = fy + ky;
                int64_t *sum = &s->sums[p * 32];

                if (x < 0 || x > fw || y < 0 || y > fh) {
                    for (unsigned ic = 0; ic < 32; ic++) {
                        f[ic] = pad;
                    }
                } else {
                    nn_fpixel(s, (int64_t)word + ky * s->reg[0x39] + p * sx +
                              kx + k * pl_px, f);
                }
                for (unsigned oc = 0; oc < 32; oc++) {
                    int64_t acc = 0;

                    for (unsigned ic = 0; ic < 32; ic++) {
                        acc += w[oc][ic] * f[ic];
                    }
                    sum[oc] += acc;
                }
            }
        }
    }
    if (imm & 1) {
        s->wr_r += ntaps * planes * sl;
    } else if (imm & 4) {
        s->wr_r = s->wr_base;
    }
}

static void nn_mac(IngenicNnaState *s, unsigned imm, int32_t word)
{
    unsigned taps[9], ntaps = 0;
    unsigned sx = s->reg[0x3a] & 1 ? 2 : 1, sy = s->reg[0x3a] & 0x10 ? 2 : 1;
    unsigned planes = s->reg[imm & 2 ? 0x3d : 0x3c] + 1, sl = nn_wbit(s) / 2;
    bool rows2 = s->reg[0x38] & 0x10;
    int fx = nn_sreg12(s, 0x2b), fy = nn_sreg12(s, 0x29);
    int fw = s->reg[0x2e], fh = s->reg[0x2c];
    int pad = s->reg[0x2f] & ((1 << nn_ifbit(s)) - 1);
    int64_t pl_px = s->reg[0x37] * nn_ifbit(s) / 2;
    int w[32][32], f[32];

    if (s->t40) {
        if (nn_ifbit(s) != 8) {
            qemu_log_mask(LOG_UNIMP, "ingenic-nna: T40 %u-bit features\n",
                          nn_ifbit(s));
            return;
        }
        nn_mac_t40(s, imm, word);
        s->reg[0x2d] = word & 0xffff;
        return;
    }
    /* a bit of 0x3e is a kernel position; the W groups go in snake order */
    for (unsigned g = 0; g < 9; g++) {
        if (s->reg[0x3e] & BIT(nn_snake[g][0] * 3 + nn_snake[g][1])) {
            taps[ntaps++] = g;
        }
    }
    for (unsigned i = 0; i < ntaps; i++) {
        unsigned ky = nn_snake[taps[i]][0], kx = nn_snake[taps[i]][1];

        for (unsigned k = 0; k < planes; k++) {
            nn_wgroup(s, s->wr_r + (k * ntaps + i) * sl, w);
            for (unsigned p = 0; p < 8; p++) {
                unsigned r = rows2 ? p >> 2 : 0, c = rows2 ? p & 3 : p;
                int x = fx + c * sx + kx, y = fy + r * sy + ky;
                int64_t *sum = &s->sums[p * 32];

                if (!(s->reg[0x3f] & BIT(p))) {
                    continue;
                }
                if (x < 0 || x > fw || y < 0 || y > fh) {
                    for (unsigned ic = 0; ic < 32; ic++) {
                        f[ic] = pad;
                    }
                } else {
                    nn_fpixel(s, (int64_t)word + (r * sy + ky) * s->reg[0x39] +
                              c * sx + kx + k * pl_px, f);
                }
                for (unsigned oc = 0; oc < 32; oc++) {
                    int64_t acc = 0;

                    for (unsigned ic = 0; ic < 32; ic++) {
                        acc += w[oc][ic] * f[ic];
                    }
                    sum[oc] += acc;
                }
            }
        }
    }
    if (imm & 1) {
        s->wr_r += ntaps * planes * sl;
    } else if (imm & 2) {
        s->wr_r = s->wr_base;
    }
    s->reg[0x2d] = word & 0xffff;
}

static uint8_t nn_quant(int64_t r, int32_t t, unsigned obits)
{
    int64_t hi = (1 << obits) - 1, q;

    t &= 0x3ffffff;
    if (!t) {
        return r >= 0 ? hi : 0;
    }
    /* floor division */
    q = r / t - (r % t && r < 0);
    return MIN(MAX(q + (1 << (obits - 1)), 0), hi);
}

static void nn_qsum(IngenicNnaState *s)
{
    unsigned obits = s->reg[0x44] * 2 + 2, sh = nn_qshift[s->reg[0x43]];
    unsigned len = obits * 32;          /* 8 pixels x 32 channels */
    uint8_t *o;

    /* the shift is for half weights: msf modes 0 and 2 sum whole ones */
    if (!s->t40 && !(s->reg[0x46] & 1)) {
        sh++;
    }

    if (obits != 8 && obits != 4) {
        qemu_log_mask(LOG_UNIMP, "ingenic-nna: %u-bit outputs\n", obits);
        return;
    }
    if (!s->bt_valid || s->out_len + len > INGENIC_NNA_OUT) {
        return;
    }
    o = &s->out[s->out_len];
    memset(o, 0, len);
    for (unsigned i = 0; i < 256; i++) {
        /* 0x48 and 0x49: the pixel each of the 8 output places takes */
        unsigned px = extract32(s->reg[0x48 + i / 128], i / 32 % 4 * 4, 3);
        int64_t r = s->ocb[px * 32 + i % 32] * (1 << sh) + s->bt[i % 32];
        uint8_t q;

        if (!s->t40) {
            r = (int32_t)(uint32_t)r;           /* a T41's wraps at 32 bits */
        }
        q = nn_quant(r, s->bt[32 + i % 32], obits);

        if (obits == 8) {
            o[i] = q;
        } else {
            o[i / 2] |= q << (4 * (i & 1));
        }
    }
    s->out_len += len;
}

static void nn_cmd(IngenicNnaState *s, unsigned imm)
{
    unsigned move = extract32(imm, 5, 3);
    bool rows2 = s->reg[0x38] & 0x10;

    if (!imm) {
        nn_reset_engine(s);
        return;
    }
    if (imm == 0x60) {
        nn_wfcw_rewind(s);
        memset(s->port_phase, 0, sizeof(s->port_phase));
        memset(s->port_half, 0, sizeof(s->port_half));
        s->wfcw_group = s->reg[0x5b];
        nn_wfcw_fetch(s, 0, true);
        nn_wfcw_fetch(s, 1, true);
        return;
    }
    if (imm & 1) {
        memcpy(s->ocb, s->sums, sizeof(s->ocb));
    }
    if (imm & 2) {
        memset(s->sums, 0, sizeof(s->sums));
    }
    if (imm & 4) {
        for (unsigned i = 0; i < 64; i++) {
            s->bt[i] = ldl_le_p(&s->btram[(s->reg[0x42] * 64 + i * 4) %
                                          INGENIC_NNA_BTRAM]);
        }
        s->bt_valid = true;
        s->reg[0x42] = (s->reg[0x42] + 4) & 0xff;
    }
    if (imm & 8) {
        nn_qsum(s);
    }
    if (move == 5) {
        unsigned d = (rows2 && !s->t40 ? 2 : 1) *
                     (s->reg[0x3a] & 0x10 ? 2 : 1);

        s->reg[0x29] = (s->reg[0x29] + d) & 0xfff;
        s->reg[0x2a] = (s->reg[0x2a] + d) & 0xff;
    } else if (move == 6 || move == 7) {
        s->reg[0x29] = (s->reg[0x29] - s->reg[0x2a]) & 0xfff;
        s->reg[0x2a] = 0;
        if (move == 6) {
            s->reg[0x2b] = (s->reg[0x2b] + (rows2 || s->t40 ? 4 : 8) *
                            (s->reg[0x3a] & 1 ? 2 : 1)) & 0xfff;
        } else if (s->t40) {
            s->wr_base = s->wr_r;       /* the next weights become the base */
        }
    }
}

static void nn_rwr(IngenicNnaState *s, unsigned r, uint32_t v)
{
    if (r >= INGENIC_NNA_REGS) {
        return;
    }
    if (nn_mask[r]) {
        v &= nn_mask[r];
    }
    s->reg[r] = v;
    if (s->t40) {
        switch (r) {
        case 0x30:
            s->wr_base = s->wr_r = v;
            break;
        case 0x40:
            s->wr_w = v;
            break;
        case 0x57:
            s->fline = v;
            break;
        case 0x5e:
            s->bt_w = v;
            break;
        }
        return;
    }
    switch (r) {
    case 0x30:
        s->wr_base = s->wr_r = v;
        s->reg[0x34] = 0;
        break;
    case 0x34:
        s->wr_base += v;
        s->wr_r = s->wr_base;
        break;
    case 0x50:
    case 0x51:
        s->port_line[r & 1] = v;
        break;
    case 0x58:
        s->wfcw_ptr = v;
        break;
    case 0x59:
        s->wfcw[s->wfcw_ptr++ & 15] = v;
        s->wfcw_stuck = true;
        break;
    case 0x5c:
        s->wr_w = v;
        break;
    case 0x5e:
        s->bt_w = v;
        break;
    }
}

/*
 * A T40's F write: the first 64 bytes of line fline, then with bit 3 the
 * second, after which fline steps by 0x50 + (imm & 3), signed.
 */
static void nn_fwrite_t40(IngenicNnaState *s, unsigned imm,
                          const uint8_t *data)
{
    nn_fput(s, s->fline, imm & 8 ? 64 : 0, data, 64, false, -1);
    if (imm & 8) {
        s->fline = (s->fline + sextract32(s->reg[0x50 + (imm & 3)], 0, 10)) %
                   NN_LINES;
    }
}

static void nn_dwr(IngenicNnaState *s, unsigned imm, const uint8_t *data)
{
    if (imm < 0x20) {
        s->wr_w %= nn_wcap(s);
        memcpy(&s->wram[s->wr_w * 256 + extract32(imm, 1, 2) * 64], data, 64);
        s->wr_w += imm & 1;
    } else if (s->t40 && imm < 0x30) {
        nn_fwrite_t40(s, imm, data);
    } else if (imm == 0x40) {
        memcpy(&s->btram[(s->bt_w++ * 64) % INGENIC_NNA_BTRAM], data, 64);
    } else if (imm == 0x20 || imm == 0x21) {
        nn_fwrite(s, imm & 1, data);
    } else {
        qemu_log_mask(LOG_UNIMP, "ingenic-nna: NNDWR 0x%x\n", imm);
    }
}

static void nn_drd(IngenicNnaState *s, unsigned imm, uint8_t *vec)
{
    memset(vec, 0, 64);
    if (imm & 0x20) {
        if (s->out_rd < s->out_len) {
            memcpy(vec, &s->out[s->out_rd], MIN(64, s->out_len - s->out_rd));
            s->out_rd += 64;
        }
        if (s->out_rd >= s->out_len) {
            s->out_len = s->out_rd = 0;
        }
    } else if (imm < 0x10) {
        unsigned k = s->t40 ? imm & 7 : imm;   /* a T40 has 4 pixels */

        for (unsigned i = 0; i < 16; i++) {
            stl_le_p(&vec[4 * i], s->ocb[k * 16 + i]);
        }
    }
}

/* register groups by imm bits 6:5, two 16-bit registers to a word */
static void nn_rrd(IngenicNnaState *s, unsigned imm, uint8_t *vec)
{
    unsigned group = extract32(imm, 5, 2);

    memset(vec, 0, 64);
    for (unsigned k = 0; k < 16; k++) {
        uint32_t v = 0;

        if (group == 3 || (group == 2 && (imm & 1))) {
            v = k < 8 ? s->wfcw[2 * k] | s->wfcw[2 * k + 1] << 16 : 0;
        } else if (group) {
            unsigned r = 0x20 * group + 2 * k;

            v = (s->reg[r] & 0xffff) | (s->reg[r + 1] & 0xffff) << 16;
        }
        stl_le_p(&vec[4 * k], v);
    }
}

void ingenic_nna_op(void *opaque, unsigned op, uint32_t imm, uint8_t *vec)
{
    IngenicNnaState *s = opaque;

    trace_ingenic_nna_op(op, imm, ldl_le_p(vec));
    switch (op) {
    case NN_RWR:
        nn_rwr(s, imm, ldl_le_p(vec));
        break;
    case NN_RRD:
        nn_rrd(s, imm, vec);
        break;
    case NN_DWR:
        nn_dwr(s, imm, vec);
        break;
    case NN_DRD:
        nn_drd(s, imm, vec);
        break;
    case NN_MAC:
        nn_mac(s, imm, ldl_le_p(vec));
        break;
    case NN_CMD:
        nn_cmd(s, imm);
        break;
    }
    if (s->log) {
        uint32_t head[2] = { cpu_to_le32(op), cpu_to_le32(imm) };

        fwrite(head, sizeof(head), 1, s->log);
        fwrite(vec, 64, 1, s->log);
    }
}

/* the channels at +0x8000, by register: 1 to the ORAM, 0 to DDR, -1 none */
static const int8_t nndma_to_oram[INGENIC_NNA_NNDMA_REGS] = {
    1, 1, 1, -1, 0, 0, -1, -1,
};

/* Between DDR and the SRAM at @offset, which way @to_sram says */
static void nndma_copy(IngenicNnaState *s, hwaddr ddr, uint32_t offset,
                       uint32_t bytes, bool to_sram)
{
    uint8_t buf[4 * KiB];

    while (bytes) {
        uint32_t n = MIN(bytes, sizeof(buf));

        if (to_sram) {
            address_space_read(&address_space_memory, ddr,
                               MEMTXATTRS_UNSPECIFIED, buf, n);
            ingenic_xburst2_sram_dma(s->sram, offset, buf, n, true);
        } else {
            ingenic_xburst2_sram_dma(s->sram, offset, buf, n, false);
            address_space_write(&address_space_memory, ddr,
                                MEMTXATTRS_UNSPECIFIED, buf, n);
        }
        ddr += n;
        offset += n;
        bytes -= n;
    }
}

static void nndma_run(IngenicNnaState *s, unsigned reg)
{
    unsigned idx = s->nndma[reg] & (NNDMA_DESCS - 1);
    uint32_t units = 0;
    uint64_t d;
    int i;

    for (i = 0; i < NNDMA_DESCS; i++) {
        uint32_t lo, hi, n;
        hwaddr ddr;
        uint32_t offset;

        d = ldq_le_p(&s->window[idx * 8]);
        lo = d;
        hi = d >> 32;
        n = extract32(lo, 1, 5) << 12 | extract32(hi, 20, 12);
        ddr = lo & ~0x3fu;
        offset = extract32(hi, 0, 20) * 64;
        nndma_copy(s, ddr, offset, (n + 1) * 64, nndma_to_oram[reg] > 0);
        units += n + 1;
        idx = (idx + 1) & (NNDMA_DESCS - 1);
        if (!(lo & 1)) {
            break;
        }
    }
    if (i == NNDMA_DESCS) {
        qemu_log_mask(LOG_GUEST_ERROR, "ingenic-nna: NNDMA chain at +0x%x "
                      "never ends\n", reg * 4);
    }
    s->nndma[reg] = (-units & 0x3fff) << 11 | idx;
}

static bool nndma_reg(hwaddr offset, unsigned *reg)
{
    *reg = (offset - NNDMA_REGS) / 4;
    return offset >= NNDMA_REGS && *reg < INGENIC_NNA_NNDMA_REGS;
}

static uint64_t nna_read(void *opaque, hwaddr offset, unsigned size)
{
    IngenicNnaState *s = opaque;
    unsigned reg;
    uint64_t v;

    if (nndma_reg(offset, &reg)) {
        v = s->nndma[reg];
        trace_ingenic_nna_read(offset, size, v);
        return v;
    }
    v = ldn_le_p(&s->window[offset], size);

    trace_ingenic_nna_read(offset, size, v);
    return v;
}

static void nna_write(void *opaque, hwaddr offset, uint64_t value,
                      unsigned size)
{
    IngenicNnaState *s = opaque;
    unsigned reg;

    trace_ingenic_nna_write(offset, size, value);
    if (nndma_reg(offset, &reg)) {
        if (nndma_to_oram[reg] < 0) {
            qemu_log_mask(LOG_UNIMP, "ingenic-nna: NNDMA +0x%x = 0x%" PRIx64
                          "\n", reg * 4, value);
            return;
        }
        s->nndma[reg] = value & (NNDMA_DESCS - 1);
        if (value & NNDMA_START) {
            nndma_run(s, reg);
        }
        return;
    }
    stn_le_p(&s->window[offset], size, value);
    if (offset < NNDMA_DESCS * 8) {
        hwaddr w = offset & ~3;
        uint32_t keep = extract64(s->desc_mask, (w & 4) * 8, 32);

        stl_le_p(&s->window[w], ldl_le_p(&s->window[w]) & keep);
    }
}

static const MemoryRegionOps nna_ops = {
    .read = nna_read,
    .write = nna_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

static void nna_reset_hold(Object *obj, ResetType type)
{
    IngenicNnaState *s = INGENIC_NNA(obj);

    memset(s->nndma, 0, sizeof(s->nndma));
    memset(s->port_phase, 0, sizeof(s->port_phase));
    s->wfcw_group = 0;
    nn_reset_engine(s);
}

/*
 * Go @slots slots of version 4 into port p's program: one for each write a
 * word counts and one for a jump. Returns how many a whole pass has if it
 * ends before that, else 0.
 */
static unsigned nn_wfcw_walk(IngenicNnaState *s, unsigned p, unsigned slots)
{
    s->port_pc[p] = s->port_count[p] = s->loop_left[p] = 0;
    for (unsigned n = 0, words = 0; n < slots && words < NN_V4_SLOTS;) {
        unsigned ctrl = extract32(nn_wfcw(s, p), 11, 4);

        n += ctrl != NN_WFCW_LC;
        if (!ctrl || ctrl == NN_WFCW_LC) {
            nn_wfcw_pass(s, p);
            words++;
        } else if (++s->port_count[p] >= ctrl) {
            s->port_count[p] = 0;
            nn_wfcw_next(s, p);
            words++;
        }
        if (!s->port_pc[p] && !s->port_count[p]) {
            return n;
        }
    }
    return 0;
}

/*
 * Version 4 kept a count of slots since NNCMD 0x60, with the program
 * unrolled, and knew no NNCMD 0x60 to be missing.
 */
static void nn_wfcw_from_v4(IngenicNnaState *s)
{
    s->wfcw_stuck = false;
    s->wfcw_group = extract32(s->reg[0x5b], 0, 1);
    for (unsigned p = 0; p < 2; p++) {
        unsigned len = extract32(s->reg[0x5a], 4 * p, 3), pass;
        uint32_t line = s->port_line[p];

        /* its NNCMD 0 left words nothing had written at 0, a jump */
        for (unsigned k = len; k < 8; k++) {
            if (!s->wfcw[8 * p + k]) {
                s->wfcw[8 * p + k] = 0x800;
            }
        }
        pass = len ? nn_wfcw_walk(s, p, NN_V4_SLOTS) : 0;
        nn_wfcw_walk(s, p, pass ? s->port_slot[p] % pass : 0);
        if (!pass && s->port_slot[p]) {
            warn_report("ingenic-nna: port %u's place in its WFCW words is "
                        "not in this version 4 state: it starts at word 0", p);
        }
        nn_wfcw_fetch(s, p, true);
        if (!s->port_slot[p]) {
            s->port_line[p] = line;     /* 0x50 may have followed 0x60 */
        }
        /* a line of one NNDWR: even but for a pair's second */
        s->port_odd[p] = (4 * nn_vec(s) == 64 ? s->port_phase[p] :
                                                s->port_half[p]) & 1;
        s->port_invert[p] = false;
    }
}

/*
 * Up to version 5 a NNDWR was written at once, and with 8-bit data the
 * program stepped after the second of a pair.
 */
static void nn_fpair_from_v5(IngenicNnaState *s)
{
    for (unsigned p = 0; p < 2; p++) {
        s->port_limit[p] = extract32(nn_wfcw(s, p), 11, 4);
        s->port_half[p] = 0;
        if (s->port_odd[p] && s->reg[0x55]) {
            s->pair_open = true;
            s->pair_held = false;
            s->pair_invert = s->port_invert[p];
            s->pair_half = 0;
            s->pair_line[0] = s->pair_line[1] = nn_fline(s, p, true);
        }
    }
}

static int nna_post_load(void *opaque, int version_id)
{
    IngenicNnaState *s = opaque;

    if (version_id < 5 && !s->t40) {
        nn_wfcw_from_v4(s);
    }
    if (version_id < 6 && !s->t40) {
        nn_fpair_from_v5(s);
    }
    s->wfcw_group &= 3;
    s->pair_half &= 1;
    return 0;
}

static bool nna_is_v4(void *opaque, int version_id)
{
    return version_id == 4;
}

static bool nna_is_v5(void *opaque, int version_id)
{
    return version_id == 5;
}

static const VMStateDescription vmstate_nna = {
    .name = TYPE_INGENIC_NNA,
    .version_id = 6,
    .minimum_version_id = 4,
    .post_load = nna_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8_ARRAY(window, IngenicNnaState, INGENIC_NNA_WINDOW),
        VMSTATE_UINT32_ARRAY(nndma, IngenicNnaState, INGENIC_NNA_NNDMA_REGS),
        VMSTATE_UINT32_ARRAY(reg, IngenicNnaState, INGENIC_NNA_REGS),
        VMSTATE_UINT16_ARRAY(wfcw, IngenicNnaState, 16),
        VMSTATE_UINT32(wfcw_ptr, IngenicNnaState),
        VMSTATE_UINT32(wr_w, IngenicNnaState),
        VMSTATE_UINT32(bt_w, IngenicNnaState),
        VMSTATE_UINT32(wr_r, IngenicNnaState),
        VMSTATE_UINT32(wr_base, IngenicNnaState),
        VMSTATE_UINT32_ARRAY(port_line, IngenicNnaState, 2),
        VMSTATE_UINT32_ARRAY(port_half, IngenicNnaState, 2),
        VMSTATE_UINT32_TEST(port_slot[0], IngenicNnaState, nna_is_v4),
        VMSTATE_UINT32_TEST(port_slot[1], IngenicNnaState, nna_is_v4),
        VMSTATE_UINT32_ARRAY(port_phase, IngenicNnaState, 2),
        VMSTATE_UNUSED_TEST(nna_is_v5, 2),
        VMSTATE_BOOL_TEST(port_odd[0], IngenicNnaState, nna_is_v5),
        VMSTATE_BOOL_TEST(port_odd[1], IngenicNnaState, nna_is_v5),
        VMSTATE_BOOL_TEST(port_invert[0], IngenicNnaState, nna_is_v5),
        VMSTATE_BOOL_TEST(port_invert[1], IngenicNnaState, nna_is_v5),
        VMSTATE_UINT32_ARRAY_V(port_pc, IngenicNnaState, 2, 5),
        VMSTATE_UINT32_ARRAY_V(port_count, IngenicNnaState, 2, 5),
        VMSTATE_UINT32_ARRAY_V(loop_start, IngenicNnaState, 2, 5),
        VMSTATE_UINT32_ARRAY_V(loop_end, IngenicNnaState, 2, 5),
        VMSTATE_UINT32_ARRAY_V(loop_left, IngenicNnaState, 2, 5),
        VMSTATE_UINT8_V(wfcw_group, IngenicNnaState, 5),
        VMSTATE_BOOL_V(wfcw_stuck, IngenicNnaState, 5),
        VMSTATE_UINT32_ARRAY_V(port_limit, IngenicNnaState, 2, 6),
        VMSTATE_BOOL_V(pair_open, IngenicNnaState, 6),
        VMSTATE_BOOL_V(pair_held, IngenicNnaState, 6),
        VMSTATE_BOOL_V(pair_invert, IngenicNnaState, 6),
        VMSTATE_UINT32_V(pair_half, IngenicNnaState, 6),
        VMSTATE_UINT32_ARRAY_V(pair_line, IngenicNnaState, 2, 6),
        VMSTATE_UINT8_ARRAY_V(pair_data, IngenicNnaState, 64, 6),
        VMSTATE_UINT32(fline, IngenicNnaState),
        VMSTATE_INT64_ARRAY(sums, IngenicNnaState, 8 * 32),
        VMSTATE_INT64_ARRAY(ocb, IngenicNnaState, 8 * 32),
        VMSTATE_INT32_ARRAY(bt, IngenicNnaState, 64),
        VMSTATE_BOOL(bt_valid, IngenicNnaState),
        VMSTATE_UINT8_ARRAY(out, IngenicNnaState, INGENIC_NNA_OUT),
        VMSTATE_UINT32(out_len, IngenicNnaState),
        VMSTATE_UINT32(out_rd, IngenicNnaState),
        VMSTATE_UINT8_ARRAY(wram, IngenicNnaState, INGENIC_NNA_WRAM),
        VMSTATE_UINT8_ARRAY(btram, IngenicNnaState, INGENIC_NNA_BTRAM),
        VMSTATE_UINT8_ARRAY(fram, IngenicNnaState, INGENIC_NNA_FRAM),
        VMSTATE_END_OF_LIST()
    }
};

static void nna_realize(DeviceState *dev, Error **errp)
{
    IngenicNnaState *s = INGENIC_NNA(dev);

    memory_region_init_io(&s->iomem, OBJECT(s), &nna_ops, s, "ingenic-nna",
                          INGENIC_NNA_WINDOW);
    sysbus_init_mmio(SYS_BUS_DEVICE(s), &s->iomem);
    if (!s->sram) {
        error_setg(errp, "ingenic-nna: the \"sram\" link is not set");
        return;
    }
    if (s->log_path) {
        s->log = fopen(s->log_path, "wb");
        if (!s->log) {
            error_setg_errno(errp, errno, "ingenic-nna: cannot open %s",
                             s->log_path);
        }
    }
}

static const Property nna_properties[] = {
    DEFINE_PROP_LINK("sram", IngenicNnaState, sram, TYPE_INGENIC_XBURST2_SRAM,
                     IngenicXBurst2SramState *),
    /* the descriptor bits the RAM keeps, high word over low */
    DEFINE_PROP_UINT64("desc-mask", IngenicNnaState, desc_mask, UINT64_MAX),
    DEFINE_PROP_STRING("log", IngenicNnaState, log_path),
    DEFINE_PROP_BOOL("t40", IngenicNnaState, t40, false),
};

static void nna_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->realize = nna_realize;
    dc->vmsd = &vmstate_nna;
    rc->phases.hold = nna_reset_hold;
    device_class_set_props(dc, nna_properties);
}

static const TypeInfo nna_type_info = {
    .name = TYPE_INGENIC_NNA,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(IngenicNnaState),
    .class_init = nna_class_init,
};

static void nna_register_types(void)
{
    type_register_static(&nna_type_info);
}

type_init(nna_register_types)
