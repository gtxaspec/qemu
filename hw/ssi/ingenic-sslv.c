/*
 * Ingenic SSI_SLV, the SPI slave of the T32 and T33
 *
 * A block of Ingenic's own, not the T31's DesignWare one: 128-word TX and
 * RX FIFOs, frames of 4 to 32 bits, a transfer count each way, and the
 * status flags in the control register. The registers are those of the
 * vendor's sample driver (sample_ssi) and of the G32S10 PM, chapter 7.5.
 *
 * An "ingenic-sslv-port" on a master's SSI bus stands for its pins:
 * -device ingenic-sslv-port,bus=ssi0,cs=1 wires it to SSI0's CE1. A
 * transfer brings 8 bits of a frame when the frame is whole bytes and the
 * whole frame otherwise, which is how the Ingenic master sends them. With
 * SSLVCTRL.CS_DIS the slave ends no frame on CE, but it still sees only the
 * transfers of its own CE. The "dreq" outputs are the TX and RX DMA
 * requests.
 *
 * Out of reset SSLVCTRL reads 0x40945e80 and SSLVFLR 0x00800080, as a
 * T40NN and a T41NQ have them in the same block. Their RX_RDFLAG stands
 * with an empty FIFO and a threshold of 0, so a threshold is met by as many
 * words as it says, where the PM asks for one more; the sample, which waits
 * for 32 words with a threshold of 32, needs it so too.
 *
 * Nothing else is measured. Assumed, where the PM leaves it open:
 *  - IRQ is set when an unmasked flag rises or a standing one is unmasked,
 *    not for as long as it stands: the sample's handler leaves the FIFO
 *    full and would never get out otherwise.
 *  - The error flags stay until the block's reset; the sample reads them
 *    after it has cleared IRQ.
 *  - A DMA request needs its direction enabled and words left to count.
 *  - TX with an empty FIFO sends zeros.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/log.h"
#include "qapi/error.h"
#include "qom/object.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/ssi/ingenic-sslv.h"
#include "migration/vmstate.h"

#define SSLV_CTRL       0x00
#define SSLV_RXC        0x04
#define SSLV_TXC        0x08
#define SSLV_RXD        0x0c
#define SSLV_TXD        0x10
#define SSLV_RXN        0x14
#define SSLV_TXN        0x18
#define SSLV_FLR        0x1c
#define SSLV_IOSIZE     0x1000

#define CTRL_CS_DIS         BIT(31)
#define CTRL_LOOP           BIT(30)
#define CTRL_TX_RDFLAG      BIT(24)
#define CTRL_TX_WRFLAG      BIT(23)
#define CTRL_TX_RDEMPTY     BIT(22)
#define CTRL_TX_WRFULL      BIT(21)
#define CTRL_TX_EMPTY       BIT(20)
#define CTRL_TX_FULL        BIT(19)
#define CTRL_RX_RDFLAG      BIT(18)
#define CTRL_RX_WRFLAG      BIT(17)
#define CTRL_RX_RDEMPTY     BIT(16)
#define CTRL_RX_WRFULL      BIT(15)
#define CTRL_RX_EMPTY       BIT(14)
#define CTRL_RX_FULL        BIT(13)
#define CTRL_RESET_SHIFT    7
#define CTRL_RESET_LENGTH   6
#define CTRL_IRQ            BIT(6)
#define CTRL_CKG_MASK       BIT(5)
#define CTRL_IRQ_MASK       BIT(4)
#define CTRL_TX_EN          BIT(1)
#define CTRL_RX_EN          BIT(0)
#define CTRL_RW             0xe000007f

#define RESET_COUNT         0x3d

/* SSLVRXC and SSLVTXC */
#define XC_MASK(v)          extract32(v, 26, 4)
#define XC_ENDIAN(v)        extract32(v, 22, 2)
#define XC_BITS(v)          extract32(v, 16, 6)
#define XC_RDTHR(v)         extract32(v, 8, 8)
#define XC_WRTHR(v)         extract32(v, 0, 8)

static void sslv_push(IngenicSslvFifo *f, uint32_t v)
{
    f->data[(f->rd + f->n++) % INGENIC_SSLV_FIFO] = v;
}

static uint32_t sslv_pop(IngenicSslvFifo *f)
{
    uint32_t v = f->data[f->rd];

    f->rd = (f->rd + 1) % INGENIC_SSLV_FIFO;
    f->n--;
    return v;
}

static uint32_t sslv_flags(IngenicSslvState *s)
{
    uint32_t space = INGENIC_SSLV_FIFO - s->tx.n;
    uint32_t v = s->errors;

    v |= s->tx.n > XC_RDTHR(s->txc) ? CTRL_TX_RDFLAG : 0;
    v |= space >= MIN(XC_WRTHR(s->txc), s->txn) ? CTRL_TX_WRFLAG : 0;
    v |= s->tx.n ? 0 : CTRL_TX_EMPTY;
    v |= space ? 0 : CTRL_TX_FULL;
    v |= s->rx.n >= MIN(XC_RDTHR(s->rxc), s->rxn) ? CTRL_RX_RDFLAG : 0;
    v |= s->rx.n < XC_WRTHR(s->rxc) ? CTRL_RX_WRFLAG : 0;
    v |= s->rx.n ? 0 : CTRL_RX_EMPTY;
    v |= s->rx.n == INGENIC_SSLV_FIFO ? CTRL_RX_FULL : 0;
    return v;
}

/* The flags that interrupt, in the order of their mask bits 29 to 26 */
static uint32_t sslv_events(IngenicSslvState *s)
{
    uint32_t f = sslv_flags(s);
    uint32_t tx = !!(f & CTRL_TX_RDFLAG) << 3 | !!(f & CTRL_TX_WRFLAG) << 2 |
                  !!(f & CTRL_TX_RDEMPTY) << 1 | !!(f & CTRL_TX_WRFULL);
    uint32_t rx = !!(f & CTRL_RX_RDFLAG) << 3 | !!(f & CTRL_RX_WRFLAG) << 2 |
                  !!(f & CTRL_RX_RDEMPTY) << 1 | !!(f & CTRL_RX_WRFULL);

    return (tx & ~XC_MASK(s->txc)) << 4 | (rx & ~XC_MASK(s->rxc));
}

static void sslv_update(IngenicSslvState *s)
{
    uint32_t events = sslv_events(s);
    uint32_t flags = sslv_flags(s);

    if (events & ~s->events) {
        s->ctrl |= CTRL_IRQ;
    }
    s->events = events;
    qemu_set_irq(s->irq, (s->ctrl & CTRL_IRQ) && !(s->ctrl & CTRL_IRQ_MASK));
    qemu_set_irq(s->dreq[0], (s->ctrl & CTRL_TX_EN) && s->txn &&
                 (flags & CTRL_TX_WRFLAG) && !(flags & CTRL_TX_FULL));
    qemu_set_irq(s->dreq[1], (s->ctrl & CTRL_RX_EN) && s->rxn &&
                 (flags & CTRL_RX_RDFLAG) && s->rx.n);
}

static void sslv_flush(IngenicSslvState *s)
{
    s->errors = 0;
    s->tx.rd = s->tx.n = s->rx.rd = s->rx.n = 0;
    s->tx_word = s->rx_word = s->tx_bit = s->rx_bit = 0;
}

static bool sslv_width_ok(uint32_t xc)
{
    return XC_BITS(xc) >= 4 && XC_BITS(xc) <= 32;
}

/*
 * Where bit i on the wire sits in the FIFO word: ENDIAN bit 1 puts the last
 * byte first, and 1 and 2 have each byte's last bit first. Frames that are
 * not whole bytes go most significant bit first only.
 */
static int sslv_bit_pos(uint32_t xc, uint32_t i)
{
    uint32_t bits = XC_BITS(xc), endian = XC_ENDIAN(xc);
    uint32_t byte, bit;

    if (bits % 8) {
        return bits - 1 - i;
    }
    byte = endian & 2 ? i / 8 : bits / 8 - 1 - i / 8;
    bit = endian == 1 || endian == 2 ? i % 8 : 7 - i % 8;
    return byte * 8 + bit;
}

static uint32_t sslv_tx_bit(IngenicSslvState *s)
{
    uint32_t v;

    if (!s->tx_bit) {
        if (s->tx.n) {
            s->tx_word = sslv_pop(&s->tx);
        } else {
            s->tx_word = 0;
            s->errors |= CTRL_TX_RDEMPTY;
        }
    }
    v = extract32(s->tx_word, sslv_bit_pos(s->txc, s->tx_bit), 1);
    s->tx_bit = (s->tx_bit + 1) % XC_BITS(s->txc);
    return v;
}

static void sslv_rx_bit(IngenicSslvState *s, uint32_t v)
{
    if (!s->rx_bit) {
        s->rx_word = 0;
    }
    s->rx_word |= v << sslv_bit_pos(s->rxc, s->rx_bit);
    s->rx_bit = (s->rx_bit + 1) % XC_BITS(s->rxc);
    if (!s->rx_bit) {
        if (s->rx.n < INGENIC_SSLV_FIFO) {
            sslv_push(&s->rx, s->rx_word);
        } else {
            s->errors |= CTRL_RX_WRFULL;
        }
    }
}

/* Bits from the master, first one topmost; the slave's own go back alike */
static uint32_t sslv_transfer(IngenicSslvState *s, uint32_t val)
{
    bool tx = (s->ctrl & CTRL_TX_EN) && sslv_width_ok(s->txc);
    bool rx = (s->ctrl & CTRL_RX_EN) && sslv_width_ok(s->rxc);
    uint32_t bits = XC_BITS(rx ? s->rxc : s->txc);
    uint32_t out = 0;

    if ((s->ctrl & CTRL_CKG_MASK) || !(tx || rx)) {
        return 0;
    }
    if (bits % 8 == 0) {
        bits = 8;
    }
    for (int i = bits - 1; i >= 0; i--) {
        uint32_t mine = tx ? sslv_tx_bit(s) : 0;

        out = out << 1 | mine;
        if (rx) {
            sslv_rx_bit(s, s->ctrl & CTRL_LOOP ? mine : extract32(val, i, 1));
        }
    }
    sslv_update(s);
    return out;
}

static uint64_t ingenic_sslv_read(void *opaque, hwaddr offset, unsigned size)
{
    IngenicSslvState *s = opaque;
    uint32_t v = 0;

    switch (offset & 0xfc) {
    case SSLV_CTRL:
        v = s->ctrl | s->reset_count << CTRL_RESET_SHIFT | sslv_flags(s);
        break;
    case SSLV_RXC:
        v = s->rxc;
        break;
    case SSLV_TXC:
        v = s->txc;
        break;
    case SSLV_RXD:
        if (s->rx.n) {
            v = sslv_pop(&s->rx);
            s->rxn -= s->rxn ? 1 : 0;
        } else {
            s->errors |= CTRL_RX_RDEMPTY;
        }
        sslv_update(s);
        break;
    case SSLV_RXN:
        v = s->rxn;
        break;
    case SSLV_TXN:
        v = s->txn;
        break;
    case SSLV_FLR:
        v = s->tx.n << 24 | (INGENIC_SSLV_FIFO - s->tx.n) << 16 |
            s->rx.n << 8 | (INGENIC_SSLV_FIFO - s->rx.n);
        break;
    }
    return v;
}

static void ingenic_sslv_write(void *opaque, hwaddr offset, uint64_t value,
                               unsigned size)
{
    IngenicSslvState *s = opaque;
    uint32_t v = value;

    switch (offset & 0xfc) {
    case SSLV_CTRL:
        if (extract32(v, CTRL_RESET_SHIFT, CTRL_RESET_LENGTH)) {
            /* A reset of that many clocks: over before the next access */
            sslv_flush(s);
        }
        s->reset_count = 0;
        s->ctrl = v & CTRL_RW;
        break;
    case SSLV_RXC:
        s->rxc = v;
        s->rx_bit = 0;
        break;
    case SSLV_TXC:
        s->txc = v;
        s->tx_bit = 0;
        break;
    case SSLV_TXD:
        if (s->tx.n < INGENIC_SSLV_FIFO) {
            sslv_push(&s->tx, v);
            s->txn -= s->txn ? 1 : 0;
        } else {
            s->errors |= CTRL_TX_WRFULL;
        }
        break;
    case SSLV_RXN:
        s->rxn = v;
        break;
    case SSLV_TXN:
        s->txn = v;
        break;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "ingenic-sslv: write of 0x%x to 0x%"
                      HWADDR_PRIx "\n", v, offset);
        return;
    }
    sslv_update(s);
}

static const MemoryRegionOps ingenic_sslv_ops = {
    .read = ingenic_sslv_read,
    .write = ingenic_sslv_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = {
        .min_access_size = 4,
        .max_access_size = 4,
    },
};

static void ingenic_sslv_reset_hold(Object *obj, ResetType type)
{
    IngenicSslvState *s = INGENIC_SSLV(obj);

    s->ctrl = CTRL_LOOP;
    s->reset_count = RESET_COUNT;
    s->rxc = s->txc = s->rxn = s->txn = 0;
    sslv_flush(s);
    s->events = sslv_events(s);
}

static void ingenic_sslv_reset_exit(Object *obj, ResetType type)
{
    sslv_update(INGENIC_SSLV(obj));
}

static void ingenic_sslv_init(Object *obj)
{
    IngenicSslvState *s = INGENIC_SSLV(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &ingenic_sslv_ops, s,
                          TYPE_INGENIC_SSLV, SSLV_IOSIZE);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);
    qdev_init_gpio_out_named(DEVICE(obj), s->dreq, "dreq", 2);
}

static int sslv_fifo_post_load(void *opaque, int version_id)
{
    IngenicSslvFifo *f = opaque;

    return f->rd >= INGENIC_SSLV_FIFO || f->n > INGENIC_SSLV_FIFO ?
           -EINVAL : 0;
}

static const VMStateDescription vmstate_sslv_fifo = {
    .name = TYPE_INGENIC_SSLV "/fifo",
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = sslv_fifo_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32_ARRAY(data, IngenicSslvFifo, INGENIC_SSLV_FIFO),
        VMSTATE_UINT32(rd, IngenicSslvFifo),
        VMSTATE_UINT32(n, IngenicSslvFifo),
        VMSTATE_END_OF_LIST()
    }
};

static int ingenic_sslv_post_load(void *opaque, int version_id)
{
    IngenicSslvState *s = opaque;

    return (s->tx_bit && s->tx_bit >= XC_BITS(s->txc)) || s->tx_bit >= 32 ||
           (s->rx_bit && s->rx_bit >= XC_BITS(s->rxc)) || s->rx_bit >= 32 ?
           -EINVAL : 0;
}

static const VMStateDescription vmstate_ingenic_sslv = {
    .name = TYPE_INGENIC_SSLV,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = ingenic_sslv_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(ctrl, IngenicSslvState),
        VMSTATE_UINT32(reset_count, IngenicSslvState),
        VMSTATE_UINT32(errors, IngenicSslvState),
        VMSTATE_UINT32(rxc, IngenicSslvState),
        VMSTATE_UINT32(txc, IngenicSslvState),
        VMSTATE_UINT32(rxn, IngenicSslvState),
        VMSTATE_UINT32(txn, IngenicSslvState),
        VMSTATE_UINT32(events, IngenicSslvState),
        VMSTATE_STRUCT(tx, IngenicSslvState, 1, vmstate_sslv_fifo,
                       IngenicSslvFifo),
        VMSTATE_STRUCT(rx, IngenicSslvState, 1, vmstate_sslv_fifo,
                       IngenicSslvFifo),
        VMSTATE_UINT32(tx_word, IngenicSslvState),
        VMSTATE_UINT32(rx_word, IngenicSslvState),
        VMSTATE_UINT32(tx_bit, IngenicSslvState),
        VMSTATE_UINT32(rx_bit, IngenicSslvState),
        VMSTATE_END_OF_LIST()
    }
};

static void ingenic_sslv_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    dc->desc = "Ingenic T32/T33 SSI_SLV SPI slave";
    dc->vmsd = &vmstate_ingenic_sslv;
    rc->phases.hold = ingenic_sslv_reset_hold;
    rc->phases.exit = ingenic_sslv_reset_exit;
}

/* The pins, on a master's SSI bus: CE active low */

static uint32_t ingenic_sslv_port_transfer(SSIPeripheral *dev, uint32_t val)
{
    return sslv_transfer(INGENIC_SSLV_PORT(dev)->slv, val);
}

static int ingenic_sslv_port_set_cs(SSIPeripheral *dev, bool level)
{
    IngenicSslvState *s = INGENIC_SSLV_PORT(dev)->slv;

    if (level && !(s->ctrl & CTRL_CS_DIS)) {
        /* A frame cut short is lost */
        s->tx_bit = s->rx_bit = 0;
    }
    return 0;
}

static void ingenic_sslv_port_realize(SSIPeripheral *dev, Error **errp)
{
    IngenicSslvPort *p = INGENIC_SSLV_PORT(dev);

    if (!p->slv) {
        bool ambiguous = false;
        Object *o = object_resolve_path_type("", TYPE_INGENIC_SSLV,
                                             &ambiguous);

        if (!o) {
            error_setg(errp, "%s: %s", TYPE_INGENIC_SSLV_PORT,
                       ambiguous ? "more than one SSI_SLV; name one with slv="
                                 : "this machine has no such SSI_SLV");
            return;
        }
        p->slv = INGENIC_SSLV(o);
    }
    if (p->slv->ported) {
        error_setg(errp, "%s: the SSI_SLV already has a port",
                   TYPE_INGENIC_SSLV_PORT);
        return;
    }
    p->slv->ported = true;
}

static const Property ingenic_sslv_port_properties[] = {
    DEFINE_PROP_LINK("slv", IngenicSslvPort, slv, TYPE_INGENIC_SSLV,
                     IngenicSslvState *),
};

static const VMStateDescription vmstate_ingenic_sslv_port = {
    .name = TYPE_INGENIC_SSLV_PORT,
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_SSI_PERIPHERAL(parent_obj, IngenicSslvPort),
        VMSTATE_END_OF_LIST()
    }
};

static void ingenic_sslv_port_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    SSIPeripheralClass *k = SSI_PERIPHERAL_CLASS(klass);

    k->realize = ingenic_sslv_port_realize;
    k->transfer = ingenic_sslv_port_transfer;
    k->set_cs = ingenic_sslv_port_set_cs;
    k->cs_polarity = SSI_CS_LOW;
    dc->desc = "Ingenic T32/T33 SSI_SLV pins on an SSI bus";
    dc->vmsd = &vmstate_ingenic_sslv_port;
    device_class_set_props(dc, ingenic_sslv_port_properties);
}

static const TypeInfo ingenic_sslv_types[] = {
    {
        .name = TYPE_INGENIC_SSLV,
        .parent = TYPE_SYS_BUS_DEVICE,
        .instance_size = sizeof(IngenicSslvState),
        .instance_init = ingenic_sslv_init,
        .class_init = ingenic_sslv_class_init,
    }, {
        .name = TYPE_INGENIC_SSLV_PORT,
        .parent = TYPE_SSI_PERIPHERAL,
        .instance_size = sizeof(IngenicSslvPort),
        .class_init = ingenic_sslv_port_class_init,
    },
};

DEFINE_TYPES(ingenic_sslv_types)
