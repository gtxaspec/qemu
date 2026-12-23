/*
 * Ingenic ISP: the horizontal lens distortion correction (HLDC)
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_INGENIC_ISP_HLDC_H
#define HW_MISC_INGENIC_ISP_HLDC_H

#include "exec/hwaddr.h"
#include "migration/vmstate.h"

#define INGENIC_HLDC_SIZE   0x48
#define INGENIC_HLDC_FIELDS 5       /* k, zoom, norm, centre, 0x24 */
#define INGENIC_HLDC_TABLES 4

typedef struct HldcTable HldcTable;

typedef struct IngenicIspHldc {
    uint32_t ctrl;                                  /* 0x00 */
    uint32_t pend[2][INGENIC_HLDC_FIELDS];          /* luma, chroma */
    uint32_t act[2][INGENIC_HLDC_FIELDS];
    uint32_t latch;                                 /* 0x44 */
    bool stuck;                                     /* until a reset */
    bool ran;                                       /* a frame has started */
    bool ctl_latch;             /* T21: 0x00 bits 0 and 4 latch, no 0x44 */
    bool wide;                  /* T23, T31: 0x44 reads both bits */

    /* host-only: the source positions of the settings last used */
    HldcTable *tab[INGENIC_HLDC_TABLES];
    unsigned tab_next;
} IngenicIspHldc;

extern const VMStateDescription vmstate_ingenic_isp_hldc;

void ingenic_hldc_free(IngenicIspHldc *h);
void ingenic_hldc_reset(IngenicIspHldc *h, bool ctl_latch, bool wide);

/* @reg within the block; @w x @h is the frame the ISP takes */
uint32_t ingenic_hldc_read(IngenicIspHldc *h, hwaddr reg, uint32_t w,
                           uint32_t ht);
void ingenic_hldc_write(IngenicIspHldc *h, hwaddr reg, uint32_t v);

/* At a frame start the settings asked for (0x44, the T21's 0x00) apply */
void ingenic_hldc_frame_start(IngenicIspHldc *h);

/* Whether, enabled, the settings stop the ISP for a @w x @h frame */
bool ingenic_hldc_stalls(IngenicIspHldc *h, uint32_t w, uint32_t ht);

/*
 * What moves the pixels of a @w x @ht frame's luma (@c 0) or chroma (1): good
 * until the next call or a reset
 */
const HldcTable *ingenic_hldc_table(IngenicIspHldc *h, unsigned c, uint32_t w,
                                    uint32_t ht);

/* Remap rows @y0 to @y1 - 1 of that plane, @bpp 1 (Y) or 2 (UV), in place */
void ingenic_hldc_remap(const HldcTable *t, uint8_t *buf, uint32_t stride,
                        unsigned bpp, uint32_t y0, uint32_t y1);

#endif
