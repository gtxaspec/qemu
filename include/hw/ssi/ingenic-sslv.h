/*
 * Ingenic SSI_SLV, the SPI slave of the T32 and T33
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_SSI_INGENIC_SSLV_H
#define HW_SSI_INGENIC_SSLV_H

#include "hw/core/sysbus.h"
#include "hw/ssi/ssi.h"
#include "qom/object.h"

#define TYPE_INGENIC_SSLV "ingenic-sslv"
OBJECT_DECLARE_SIMPLE_TYPE(IngenicSslvState, INGENIC_SSLV)

#define TYPE_INGENIC_SSLV_PORT "ingenic-sslv-port"
OBJECT_DECLARE_SIMPLE_TYPE(IngenicSslvPort, INGENIC_SSLV_PORT)

#define INGENIC_SSLV_FIFO   128

typedef struct IngenicSslvFifo {
    uint32_t data[INGENIC_SSLV_FIFO];
    uint32_t rd, n;
} IngenicSslvFifo;

struct IngenicSslvState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;
    qemu_irq dreq[2];           /* TX and RX DMA requests */

    uint32_t ctrl;              /* the writable bits */
    uint32_t reset_count;       /* SSLVCTRL.RESET as it reads */
    uint32_t errors;            /* SSLVCTRL's four error flags */
    uint32_t rxc, txc, rxn, txn;
    uint32_t events;            /* unmasked flags, to tell a new one */

    IngenicSslvFifo tx, rx;
    uint32_t tx_word, rx_word;  /* the frames on the wire ... */
    uint32_t tx_bit, rx_bit;    /* ... and the bits of them gone by */

    bool ported;                /* a port drives it */
};

struct IngenicSslvPort {
    SSIPeripheral parent_obj;

    IngenicSslvState *slv;
};

#endif
