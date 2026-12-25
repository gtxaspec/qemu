/*
 * Holds on the guest's clock while the host does a device's work
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/aio.h"
#include "qemu/main-loop.h"
#include "qemu/rcu.h"
#include "qemu/thread.h"
#include "system/cpus.h"
#include "system/cpu-timers.h"
#include "system/runstate.h"
#include "qemu/timer.h"
#include "hw/core/cpu.h"
#include "hw/misc/ingenic-hold.h"

static QemuMutex hold_lock;     /* a hold may come without the BQL */
static int holds;

/*
 * Whether ingenic_hold_pause() paused the vCPUs (under the BQL):
 * cpu_resume() resets a vCPU's pending exception, so one still running must
 * not be resumed
 */
static bool paused;

static void __attribute__((constructor)) ingenic_hold_init(void)
{
    qemu_mutex_init(&hold_lock);
}

void ingenic_hold(void)
{
    qemu_mutex_lock(&hold_lock);
    if (holds++ == 0 && runstate_is_running()) {
        cpu_disable_ticks();
    }
    qemu_mutex_unlock(&hold_lock);
}

void ingenic_hold_release(void)
{
    qemu_mutex_lock(&hold_lock);
    /* a stop in the meantime has the clock and the vCPUs: cont restarts them */
    if (--holds == 0 && runstate_is_running()) {
        cpu_enable_ticks();
        if (paused) {
            paused = false;
            resume_all_vcpus();
        }
    }
    qemu_mutex_unlock(&hold_lock);
}

void ingenic_hold_pause(void)
{
    if (qatomic_read(&holds) && runstate_is_running() && !paused) {
        paused = true;
        pause_all_vcpus();
    }
}

void ingenic_hold_stopped(void)
{
    paused = false;
}

static void *hold_context_thread(void *opaque)
{
    rcu_register_thread();
    qemu_set_current_aio_context(opaque);
    for (;;) {
        aio_poll(opaque, true);
    }
    return NULL;
}

AioContext *ingenic_hold_context(Error **errp)
{
    static AioContext *ctx;
    static QemuThread thread;

    if (!ctx) {
        ctx = aio_context_new(errp);
        if (ctx) {
            qemu_thread_create(&thread, "ingenic-due", hold_context_thread,
                               ctx, QEMU_THREAD_DETACHED);
        }
    }
    return ctx;
}

#ifdef CONFIG_LINUX
/*
 * A vCPU that is ready to run while the host has no CPU for it loses that
 * time, though the guest's clock counts it. The kernel adds the waits up as
 * the thread gets a CPU (schedstat's second number, in ns): the clock is
 * then held for as long, less what it has been held for anyway, so that over
 * a few ms the guest's clock and its vCPUs have had the same time.
 */
#define CPU_WAITS_NS        (200 * SCALE_MS)
#define CPU_WAITS_STEP_US   1000
#define CPU_WAITS_HOLD_US   5000
#define CPU_WAITS_MIN_NS    (100 * SCALE_US)
#define CPU_WAITS_CPUS      8

static int64_t cpu_waits_until;     /* get_clock() (atomic) */
static QemuEvent cpu_waits_event;

/* How long the vCPU that waited the most did since the last call */
static uint64_t cpu_waits_read(void)
{
    static struct {
        int fd;                     /* + 1 */
        uint64_t waited;
    } cpus[CPU_WAITS_CPUS];
    uint64_t most = 0;
    CPUState *cpu;

    RCU_READ_LOCK_GUARD();
    CPU_FOREACH(cpu) {
        int i = cpu->cpu_index;
        uint64_t ran, waited;
        char buf[96];
        ssize_t n;

        if (i >= CPU_WAITS_CPUS || !cpu->thread_id) {
            continue;
        }
        if (!cpus[i].fd) {
            snprintf(buf, sizeof(buf), "/proc/self/task/%d/schedstat",
                     cpu->thread_id);
            cpus[i].fd = open(buf, O_RDONLY | O_CLOEXEC) + 1;
        }
        n = pread(cpus[i].fd - 1, buf, sizeof(buf) - 1, 0);
        if (n <= 0) {
            continue;
        }
        buf[n] = '\0';
        if (sscanf(buf, "%" SCNu64 " %" SCNu64, &ran, &waited) == 2) {
            most = MAX(most, waited - cpus[i].waited);
            cpus[i].waited = waited;
        }
    }
    return most;
}

static void *cpu_waits_thread(void *opaque)
{
    int64_t host = 0, guest = 0, owed = 0;
    bool first = true;

    rcu_register_thread();
    for (;;) {
        int64_t held, waited;

        if (get_clock() > qatomic_read(&cpu_waits_until)) {
            qemu_event_reset(&cpu_waits_event);
            if (get_clock() > qatomic_read(&cpu_waits_until)) {
                qemu_event_wait(&cpu_waits_event);
            }
            first = true;
        }
        waited = cpu_waits_read();
        if (waited < CPU_WAITS_MIN_NS) {
            waited = 0;             /* an idle host's, as threads wake */
        }
        held = guest - host;
        host = get_clock();
        guest = cpu_get_clock();
        held += host - guest;
        owed = first ? 0 : MAX(0, owed + waited - held);
        first = false;
        if (owed < CPU_WAITS_MIN_NS) {
            g_usleep(CPU_WAITS_STEP_US);
            continue;
        }
        ingenic_hold();
        g_usleep(MIN(owed / SCALE_US, CPU_WAITS_HOLD_US));
        bql_lock();
        ingenic_hold_release();
        bql_unlock();
    }
    return NULL;
}

void ingenic_hold_cpu_waits(void)
{
    static QemuThread thread;
    static bool started;

    qatomic_set(&cpu_waits_until, get_clock() + CPU_WAITS_NS);
    if (!started) {
        started = true;
        qemu_event_init(&cpu_waits_event, true);
        qemu_thread_create(&thread, "ingenic-hold", cpu_waits_thread, NULL,
                           QEMU_THREAD_DETACHED);
    }
    qemu_event_set(&cpu_waits_event);
}
#else
void ingenic_hold_cpu_waits(void)
{
}
#endif
