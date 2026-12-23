/*
 * Ingenic NNA: the T40's, T41's and A1's neural network accelerator
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_INGENIC_NNA_H
#define HW_MISC_INGENIC_NNA_H

#include "qemu/units.h"
#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "hw/misc/ingenic-xburst2-sram.h"

#define TYPE_INGENIC_NNA "ingenic-nna"
OBJECT_DECLARE_SIMPLE_TYPE(IngenicNnaState, INGENIC_NNA)

#define INGENIC_NNA_WINDOW      (64 * KiB)  /* NNDMA and its descriptors */
#define INGENIC_NNA_NNDMA_REGS  8
#define INGENIC_NNA_REGS        0x80
#define INGENIC_NNA_WRAM        (576 * KiB) /* a T40's 3x3 W; a T41 uses 72 */
#define INGENIC_NNA_BTRAM       (16 * KiB)
#define INGENIC_NNA_FRAM        (128 * KiB) /* 1024 lines of 128 bytes */
#define INGENIC_NNA_OUT         1024

struct IngenicNnaState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;

    IngenicXBurst2SramState *sram;  /* the ORAM, in the SRAM it shares */
    uint64_t desc_mask;
    bool t40;                   /* the T40's engine (4-pixel MACs) */
    char *log_path;
    FILE *log;

    uint8_t window[INGENIC_NNA_WINDOW];
    uint32_t nndma[INGENIC_NNA_NNDMA_REGS];

    /* the engine the NN instructions drive */
    uint32_t reg[INGENIC_NNA_REGS];
    uint16_t wfcw[16];
    uint32_t wfcw_ptr;
    uint32_t wr_w;              /* W write entry (256 bytes) */
    uint32_t bt_w;              /* BT write unit (64 bytes) */
    uint32_t wr_r;              /* W read entry */
    uint32_t wr_base;
    uint32_t port_line[2];      /* F write line, per port */
    uint32_t port_half[2];      /* 16-bit data: at the line's second half */
    uint32_t port_phase[2];     /* lines past port_line, in a 0x5b group */
    uint32_t port_pc[2];        /* the port's WFCW word */
    uint32_t port_count[2];     /* steps that word has made, */
    uint32_t port_limit[2];     /* of this many: its count when it began */
    uint32_t loop_start[2];     /* the port's LC loop: its first word, */
    uint32_t loop_end[2];       /* the word after its last */
    uint32_t loop_left[2];      /* and the passes to come */
    uint8_t wfcw_group;         /* 0x5b at the last NNCMD 0x60 */
    bool wfcw_stuck;            /* both ports stay on their words */
    bool stuck_logged;
    bool pair_open;             /* the second NNDWR of 128 bytes is due */
    bool pair_held;             /* the first is in pair_data */
    bool pair_invert;           /* its top bits inverted */
    uint32_t pair_half;         /* the 128 bytes go to a line's second half */
    uint32_t pair_line[2];      /* or to these lines */
    uint8_t pair_data[64];
    /* only loaded: version 4's position, version 5's open pairs */
    uint32_t port_slot[2];
    bool port_odd[2];
    bool port_invert[2];
    uint32_t fline;             /* T40: the F write line */
    int64_t sums[8 * 32];       /* [pixel][output channel] */
    int64_t ocb[8 * 32];        /* the sums CPOC copied */
    int32_t bt[64];             /* B[32], T[32] that RDBT latched */
    bool bt_valid;
    uint8_t out[INGENIC_NNA_OUT];
    uint32_t out_len, out_rd;
    uint8_t wram[INGENIC_NNA_WRAM];
    uint8_t btram[INGENIC_NNA_BTRAM];
    uint8_t fram[INGENIC_NNA_FRAM];
};

/* MXU3's NN instructions land here (wired to MIPSCPU's nna_op) */
void ingenic_nna_op(void *opaque, unsigned op, uint32_t imm, uint8_t *vec);

#endif /* HW_MISC_INGENIC_NNA_H */
