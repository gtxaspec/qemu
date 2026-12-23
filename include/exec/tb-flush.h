/*
 * tb-flush prototype for use by the rest of the system.
 *
 * Copyright (c) 2022 Linaro Ltd
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef _TB_FLUSH_H_
#define _TB_FLUSH_H_

#include "exec/vaddr.h"

/**
 * tb_flush__exclusive_or_serial()
 *
 * Used to flush all the translation blocks in the system.  Mostly this is
 * used to empty the code generation buffer after it is full.  Sometimes it
 * is used when it is simpler to flush everything than work out which
 * individual translations are now invalid.
 *
 * Must be called from an exclusive or serial context, e.g. start_exclusive,
 * vm_stop, or when there is only one vcpu.  Note that start_exclusive cannot
 * be called from within the cpu run loop, so this cannot be called from
 * within target code.
 */
void tb_flush__exclusive_or_serial(void);

/**
 * queue_tb_flush() - add flush to the cpu work queue
 * @cs: CPUState
 *
 * Flush all translation blocks the next time @cs processes the work queue.
 * This should generally be followed by cpu_loop_exit(), so that the work
 * queue is processed promptly.
 */
void queue_tb_flush(CPUState *cs);

void tcg_flush_jmp_cache(CPUState *cs);

/**
 * tcg_set_jmp_cache_space() - change the jump cache's address space
 * @cs: CPUState, running this or stopped
 * @from: the address space (the ASID) the guest leaves, not 0
 * @to: the one it enters, not 0
 * @first: the first address that is the same in all of them
 * @last: the last such address
 *
 * From here on a TB is found in the jump cache only if it was put there in
 * @to or its PC is a shared one, so that a guest finds its TBs again when it
 * returns to an address space. A page flush drops a PC's TBs in every space.
 * What was put there since the space last changed by other means than this
 * (a reset, a snapshot) goes. For guests with 32-bit addresses.
 */
void tcg_set_jmp_cache_space(CPUState *cs, uint32_t from, uint32_t to,
                             vaddr first, vaddr last);

#endif /* _TB_FLUSH_H_ */
