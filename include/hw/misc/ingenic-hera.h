/*
 * Ingenic HERA video encoder (T32)
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_INGENIC_HERA_H
#define HW_MISC_INGENIC_HERA_H

#include "hw/core/sysbus.h"
#include "qom/object.h"
#include "hw/misc/ingenic-isp.h"
#include "hw/misc/ingenic-enc-capture.h"
#include "hw/misc/ingenic-enc-tap.h"

#define TYPE_INGENIC_HERA "ingenic-hera"
OBJECT_DECLARE_SIMPLE_TYPE(IngenicHeraState, INGENIC_HERA)

#define INGENIC_HERA_IOSIZE     0xa0000     /* 20 modules, 0x8000 apart */

typedef struct IngenicHeraJob IngenicHeraJob;

#define INGENIC_HERA_CODERS     4
#define INGENIC_HERA_FRAMES     4

struct IngenicHeraState {
    /*< private >*/
    SysBusDevice parent_obj;
    /*< public >*/

    MemoryRegion iomem;
    qemu_irq irq;

    uint32_t *regs;             /* the whole window, INGENIC_HERA_IOSIZE */
    IngenicHeraJob *job;        /* in flight, or its stream half sent */
    GHashTable *refs;           /* references kept here, by ring */
    IngenicIspState *isp;       /* whose channel 0 comes over IVDC */
    /* H.264 coders idle between jobs, by picture size: host state */
    struct IngenicAvpuH264 *coders[INGENIC_HERA_CODERS];
    struct IngenicAvpuHevc *hevc[INGENIC_HERA_CODERS];  /* and H.265 ones */
    struct {
        uint8_t *buf;
        size_t n;
    } frames[INGENIC_HERA_FRAMES];      /* pictures' buffers, idle too */
    IngenicEncCapture capture;
    IngenicEncTap tap;
    uint32_t h265_threads;      /* host threads for an H.265 picture */
    uint32_t bsfull_overshoot;  /* bytes past a half at a BSFULL stop */
    char *h264_motion;          /* "off" or "search" */
    char *h265_motion;          /* "off" or "search" */
    uint32_t h264_threads;      /* host threads for the vector search */
    bool silicon_time;          /* a job takes the part's time, or more */
    int64_t ivdc_end;           /* when it is through the last IVDC frame */
    QEMUTimer *hold;            /* ends a job the host coded sooner */
};

/*
 * The IVDC tells which frame VPU0 took: its last line leaves the ISP at
 * @end (guest time), lines of @line_ns
 */
void ingenic_hera_ivdc_frame(IngenicHeraState *s, int64_t end,
                             int64_t line_ns);

#endif /* HW_MISC_INGENIC_HERA_H */
