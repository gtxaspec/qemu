/*
 * Holds on the guest's clock while the host does a device's work
 *
 * A device that knows how long the part takes for a job holds the guest's
 * clock while the host is still at it past that time: the virtual clock is
 * stopped, at once, without a run state change, so nothing else sees a stop.
 * The vCPUs run on. There is one guest clock, so the holds are counted over
 * all the devices.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_MISC_INGENIC_HOLD_H
#define HW_MISC_INGENIC_HOLD_H

/* From any thread, without the BQL if need be */
void ingenic_hold(void);

/* With the BQL; the last one lets the clock (and paused vCPUs) go on */
void ingenic_hold_release(void);

/* Pause the vCPUs too if a hold is on: with the BQL, from a bottom half */
void ingenic_hold_pause(void);

/* The machine stopped: the stop has the vCPUs now */
void ingenic_hold_stopped(void);

/*
 * An AioContext with a light thread of its own, for the timers of jobs: the
 * main loop's come as late as the main loop is busy. A timer's callback
 * holds the clock and has a bottom half do the rest with the BQL, as
 * pause_all_vcpus() waits with the BQL for the callbacks. With the BQL.
 */
AioContext *ingenic_hold_context(Error **errp);

/*
 * For the next 200 ms the guest's clock leaves out the time its vCPUs wait
 * for a host CPU (on Linux hosts): for a device whose jobs the guest has to
 * answer in time. With the BQL, and not under qtest's clock or icount.
 */
void ingenic_hold_cpu_waits(void);

#endif
