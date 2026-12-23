/*
 * The coders' pixel loops under GCC
 *
 * GCC at -O2 vectorises only loops whose iteration count it knows; the
 * coders' search and transform loops need -O3 for that, which clang does at
 * -O2. Include after qemu/osdep.h.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_INGENIC_GCC_O3_H
#define HW_MISC_INGENIC_GCC_O3_H

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize ("O3")
#endif

#endif
