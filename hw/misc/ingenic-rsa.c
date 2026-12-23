/*
 * Ingenic RSA hardware accelerator emulation
 *
 * The T31 bootrom uses this for RSA-2048 signature verification.
 * Registers, as a T23N has them (measured with a bare-metal program that
 * ran one operation, then changed only some operands before the next):
 *   0x00  RSAC. Bit 0 enables. While it is 0 the block is in reset: the
 *         register reads 0x00030200, the other bits don't stick, words
 *         written to an operand are lost and all three operands are 0 at
 *         the next enable. Bit 7 picks 2048 bits. Bit 1 (PERS) starts the
 *         pre-processing of the modulus, bit 2 (PERD) says it is done and
 *         bit 3 (PERC) clears that; bits 4 (RSAS), 5 (RSAD) and 6 (RSAC)
 *         are the same for the operation. Bit 9 is set while there is no
 *         result word to read: before an operation, and again after 32 or
 *         64 reads.
 *   0x04  exponent, 0x08 modulus, 0x0C message: shift registers of 64
 *         words, most significant first, each write moving the rest up.
 *         An operation leaves them as they are. In 1024-bit mode the low
 *         32 words of the exponent count.
 *   0x10  result, 32 or 64 words, least significant first
 * With the upper half of a 2048-bit modulus 0, or all of it, PERD never
 * comes; the model asks for a leading word that is not 0. A 1024-bit
 * operation that follows a 2048-bit one without a new enable gives 0 on a
 * T23N whatever the operands; the model works it out from the low words.
 * An operand's register reads back its last word here; on silicon it
 * can't be read. The other parts have the same driver and are not measured.
 *
 * The T33's (from its U-Boot's jz_rsa_PRJ008; no T33 to check):
 * RSAC bits 10:4 the modulus in words (32 or 64) and bit 0 starting the
 * operation; the message (0x0C) and exponent 64 words each, most
 * significant first; the modulus (0x08) its words, after which RSAINFO
 * (0x18) bit 4 is set; the result at 0x10, least significant word first,
 * with RSAINFO bit 0; RSACLR (0x14) clears either bit.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/bitops.h"
#include "hw/core/qdev-properties.h"
#include "hw/misc/ingenic-rsa.h"
#include "migration/vmstate.h"
#include "trace.h"
#include <gmp.h>

#define RSA_CTRL     0x00
#define RSA_EXP      0x04
#define RSA_MODIN    0x08
#define RSA_MSGIN    0x0C
#define RSA_DOUT     0x10

#define RSA_CTRL_ENABLE (1 << 0)
#define RSA_CTRL_PERS   (1 << 1)
#define RSA_CTRL_PERD   (1 << 2)
#define RSA_CTRL_PERC   (1 << 3)
#define RSA_CTRL_RSAS   (1 << 4)
#define RSA_CTRL_RSAD   (1 << 5)
#define RSA_CTRL_RSAC   (1 << 6)
#define RSA_CTRL_2048   (1 << 7)
#define RSA_CTRL_BUSY   (1 << 9)
#define RSA_CTRL_RESET  0x00030200
#define RSA_CTRL_STATUS (RSA_CTRL_PERD | RSA_CTRL_RSAD | RSA_CTRL_BUSY)

#define RSA_CLR         0x14        /* the T33's */
#define RSA_INFO        0x18
#define RSA_INFO_DONE   (1 << 0)
#define RSA_INFO_N_DONE (1 << 4)

/* Shift @value into a 64-word operand, most significant word first */
static void ingenic_rsa_shift(uint32_t *words, uint32_t value)
{
    memmove(words, words + 1, (INGENIC_RSA_MAXWORDS - 1) * sizeof(*words));
    words[INGENIC_RSA_MAXWORDS - 1] = value;
}

static void ingenic_rsa_t33_compute(IngenicRsaState *s)
{
    mpz_t mod, msg, exp, res;
    size_t count = 0;

    mpz_inits(mod, msg, exp, res, NULL);
    mpz_import(mod, s->nwords, 1, 4, 0, 0, s->modulus);
    mpz_import(msg, INGENIC_RSA_MAXWORDS, 1, 4, 0, 0, s->message);
    mpz_import(exp, INGENIC_RSA_MAXWORDS, 1, 4, 0, 0, s->exponent);
    if (mpz_sgn(mod) > 0) {
        mpz_powm(res, msg, exp, mod);
    }
    memset(s->result, 0, sizeof(s->result));
    mpz_export(s->result, &count, -1, 4, 0, 0, res);
    mpz_clears(mod, msg, exp, res, NULL);
    s->res_pos = 0;
    s->info |= RSA_INFO_DONE;
}

static uint64_t ingenic_rsa_t33_read(IngenicRsaState *s, hwaddr offset)
{
    switch (offset) {
    case RSA_CTRL:
        return s->reg_ctrl;
    case RSA_EXP:
        return s->reg_exp;
    case RSA_DOUT:
        return s->res_pos < s->nwords ? s->result[s->res_pos++] : 0;
    case RSA_INFO:
        return s->info;
    default:
        return 0;
    }
}

static void ingenic_rsa_t33_write(IngenicRsaState *s, hwaddr offset,
                                     uint32_t value)
{
    switch (offset) {
    case RSA_CTRL: {
        bool start = (value & RSA_CTRL_ENABLE) &&
                     !(s->reg_ctrl & RSA_CTRL_ENABLE);
        uint32_t nw = extract32(value, 4, 7);

        /* An operation ends with the enable off: the modulus starts over */
        if (!(value & RSA_CTRL_ENABLE) && (s->reg_ctrl & RSA_CTRL_ENABLE)) {
            s->mod_pos = 0;
        }
        s->reg_ctrl = value;
        s->nwords = nw && nw <= INGENIC_RSA_MAXWORDS ? nw
                                                     : INGENIC_RSA_MAXWORDS;
        if (start) {
            ingenic_rsa_t33_compute(s);
        }
        break;
    }
    case RSA_EXP:
        ingenic_rsa_shift(s->exponent, value);
        s->reg_exp = value;
        break;
    case RSA_MODIN:
        if (s->mod_pos >= s->nwords) {
            s->mod_pos = 0;
        }
        s->modulus[s->mod_pos++] = value;
        if (s->mod_pos >= s->nwords) {
            s->info |= RSA_INFO_N_DONE;
        }
        break;
    case RSA_MSGIN:
        ingenic_rsa_shift(s->message, value);
        break;
    case RSA_CLR:
        s->info &= ~(value & (RSA_INFO_DONE | RSA_INFO_N_DONE));
        if (value & RSA_INFO_N_DONE) {
            s->mod_pos = 0;
        }
        break;
    default:
        break;
    }
}

static void ingenic_rsa_compute(IngenicRsaState *s)
{
    uint32_t nw = s->nwords, top = INGENIC_RSA_MAXWORDS - nw;
    mpz_t mod, msg, exp, res;
    size_t count = 0;

    mpz_inits(mod, msg, exp, res, NULL);
    mpz_import(mod, nw, 1, 4, 0, 0, s->modulus + top);
    mpz_import(msg, nw, 1, 4, 0, 0, s->message + top);
    mpz_import(exp, nw, 1, 4, 0, 0, s->exponent + top);
    if (mpz_sgn(mod) > 0) {
        mpz_powm(res, msg, exp, mod);
    }
    memset(s->result, 0, sizeof(s->result));
    mpz_export(s->result, &count, -1, 4, 0, 0, res);
    mpz_clears(mod, msg, exp, res, NULL);

    s->computed = true;
    s->res_pos = 0;
    s->reg_ctrl &= ~RSA_CTRL_BUSY;
    trace_ingenic_rsa_modexp(nw, s->reg_exp, s->message[top], s->modulus[top],
                             s->result[0]);
}

static uint64_t ingenic_rsa_read(void *opaque, hwaddr offset, unsigned size)
{
    IngenicRsaState *s = INGENIC_RSA(opaque);
    uint32_t v;

    if (s->t33) {
        return ingenic_rsa_t33_read(s, offset);
    }
    switch (offset) {
    case RSA_CTRL:
        return s->reg_ctrl;
    case RSA_EXP:
        return s->reg_exp;
    case RSA_DOUT:
        if (!s->computed || s->res_pos >= s->nwords) {
            return 0;
        }
        v = s->result[s->res_pos++];
        if (s->res_pos == s->nwords) {
            s->reg_ctrl |= RSA_CTRL_BUSY;
        }
        return v;
    default:
        return 0;
    }
}

static void ingenic_rsa_disable(IngenicRsaState *s)
{
    s->reg_ctrl = RSA_CTRL_RESET;
    s->reg_exp = 0;
    memset(s->exponent, 0, sizeof(s->exponent));
    memset(s->modulus, 0, sizeof(s->modulus));
    memset(s->message, 0, sizeof(s->message));
    s->computed = false;
    s->res_pos = 0;
}

static void ingenic_rsa_ctrl_write(IngenicRsaState *s, uint32_t value)
{
    uint32_t old = s->reg_ctrl, start = value & ~old;

    if (!(value & RSA_CTRL_ENABLE)) {
        ingenic_rsa_disable(s);
        return;
    }
    s->reg_ctrl = (value & ~RSA_CTRL_STATUS) | (old & RSA_CTRL_STATUS);
    s->nwords = value & RSA_CTRL_2048 ? 64 : 32;
    if (value & RSA_CTRL_PERC) {
        s->reg_ctrl &= ~RSA_CTRL_PERD;
    }
    if (value & RSA_CTRL_RSAC) {
        s->reg_ctrl &= ~RSA_CTRL_RSAD;
    }
    if (start & RSA_CTRL_PERS) {
        if (s->modulus[INGENIC_RSA_MAXWORDS - s->nwords]) {
            s->reg_ctrl |= RSA_CTRL_PERD;
        } else {
            qemu_log_mask(LOG_GUEST_ERROR, "ingenic-rsa: a modulus with a "
                          "leading word of 0 never gets ready\n");
        }
    }
    if (start & RSA_CTRL_RSAS) {
        ingenic_rsa_compute(s);
        s->reg_ctrl |= RSA_CTRL_RSAD;
    }
}

static void ingenic_rsa_write(void *opaque, hwaddr offset,
                              uint64_t value, unsigned size)
{
    IngenicRsaState *s = INGENIC_RSA(opaque);

    if (s->t33) {
        ingenic_rsa_t33_write(s, offset, value);
        return;
    }
    if (offset == RSA_CTRL) {
        ingenic_rsa_ctrl_write(s, value);
        return;
    }
    if (!(s->reg_ctrl & RSA_CTRL_ENABLE)) {
        return;
    }
    switch (offset) {
    case RSA_EXP:
        ingenic_rsa_shift(s->exponent, value);
        s->reg_exp = value;
        break;
    case RSA_MODIN:
        ingenic_rsa_shift(s->modulus, value);
        break;
    case RSA_MSGIN:
        ingenic_rsa_shift(s->message, value);
        break;
    default:
        break;
    }
}

static const MemoryRegionOps ingenic_rsa_ops = {
    .read = ingenic_rsa_read,
    .write = ingenic_rsa_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
    .impl  = { .min_access_size = 4, .max_access_size = 4 },
};

static void ingenic_rsa_reset_hold(Object *obj, ResetType type)
{
    IngenicRsaState *s = INGENIC_RSA(obj);
    s->reg_ctrl = RSA_CTRL_RESET;
    s->info = 0;
    s->reg_exp = 0;
    memset(s->exponent, 0, sizeof(s->exponent));
    s->mod_pos = 0;
    s->msg_pos = 0;
    s->res_pos = 0;
    s->nwords = 64;
    s->computed = false;
    memset(s->modulus, 0, sizeof(s->modulus));
    memset(s->message, 0, sizeof(s->message));
    memset(s->result, 0, sizeof(s->result));
}

static void ingenic_rsa_realize(DeviceState *dev, Error **errp)
{
}

static void ingenic_rsa_init(Object *obj)
{
    IngenicRsaState *s = INGENIC_RSA(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &ingenic_rsa_ops, s,
                          TYPE_INGENIC_RSA, INGENIC_RSA_IOSIZE);
    sysbus_init_mmio(sbd, &s->iomem);
}

/*
 * Up to version 3 an operand's words filled its array from the front: @pos
 * of them so far, 0 or @nwords once it is whole
 */
static void ingenic_rsa_align_operand(uint32_t *words, uint32_t pos,
                                      uint32_t nwords)
{
    uint32_t n = pos ? MIN(pos, nwords) : nwords;
    uint32_t top = INGENIC_RSA_MAXWORDS - n;

    memmove(words + top, words, n * sizeof(*words));
    memset(words, 0, top * sizeof(*words));
}

static int ingenic_rsa_post_load(void *opaque, int version_id)
{
    IngenicRsaState *s = opaque;

    /* Indices a state file could set past the operands */
    if (MAX(MAX(s->mod_pos, s->msg_pos), MAX(s->res_pos, s->nwords)) >
        INGENIC_RSA_MAXWORDS) {
        return -EINVAL;
    }
    if (!s->t33 && s->nwords != 32) {
        s->nwords = 64;
    }
    if (version_id < 4 && !s->t33) {
        ingenic_rsa_align_operand(s->modulus, s->mod_pos, s->nwords);
        ingenic_rsa_align_operand(s->message, s->msg_pos, s->nwords);
        /* and the result was worked out as its first word was read */
        if (!s->computed && !(s->reg_ctrl & RSA_CTRL_BUSY)) {
            ingenic_rsa_compute(s);
        }
    }
    return 0;
}

static const VMStateDescription vmstate_ingenic_rsa = {
    .name = TYPE_INGENIC_RSA,
    .version_id = 4,
    .minimum_version_id = 1,
    .post_load = ingenic_rsa_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(reg_ctrl, IngenicRsaState),
        VMSTATE_UINT32_V(reg_exp, IngenicRsaState, 2),
        VMSTATE_UINT32_ARRAY_V(exponent, IngenicRsaState,
                               INGENIC_RSA_MAXWORDS, 3),
        VMSTATE_UINT32_V(info, IngenicRsaState, 3),
        VMSTATE_UINT32_ARRAY_V(modulus, IngenicRsaState,
                               INGENIC_RSA_MAXWORDS, 2),
        VMSTATE_UINT32_ARRAY_V(message, IngenicRsaState,
                               INGENIC_RSA_MAXWORDS, 2),
        VMSTATE_UINT32_ARRAY_V(result, IngenicRsaState,
                               INGENIC_RSA_MAXWORDS, 2),
        VMSTATE_UINT32_V(mod_pos, IngenicRsaState, 2),
        VMSTATE_UINT32_V(msg_pos, IngenicRsaState, 2),
        VMSTATE_UINT32_V(res_pos, IngenicRsaState, 2),
        VMSTATE_UINT32_V(nwords, IngenicRsaState, 2),
        VMSTATE_BOOL_V(computed, IngenicRsaState, 2),
        VMSTATE_END_OF_LIST()
    }
};

static const Property ingenic_rsa_properties[] = {
    DEFINE_PROP_BOOL("t33", IngenicRsaState, t33, false),
};

static void ingenic_rsa_class_init(ObjectClass *oc, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(oc);
    ResettableClass *rc = RESETTABLE_CLASS(oc);

    dc->realize = ingenic_rsa_realize;
    dc->vmsd = &vmstate_ingenic_rsa;
    device_class_set_props(dc, ingenic_rsa_properties);
    rc->phases.hold = ingenic_rsa_reset_hold;
}

static const TypeInfo ingenic_rsa_type_info = {
    .name = TYPE_INGENIC_RSA,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(IngenicRsaState),
    .instance_init = ingenic_rsa_init,
    .class_init = ingenic_rsa_class_init,
};

static void ingenic_rsa_register_types(void)
{
    type_register_static(&ingenic_rsa_type_info);
}

type_init(ingenic_rsa_register_types)
