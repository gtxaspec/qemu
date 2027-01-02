..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _ingenic-cpu:

Ingenic timing, watchdog and caches
===================================

What the machines do with time, and with the caches.

Timing
------

Guest time follows the host clock and the CPU clock comes from the CPM,
so U-Boot and Linux delays last as long as on the boards. Code runs at
QEMU's own speed, measured against T21, T31 and T41 silicon: integer code
1.5-3x faster than the chip, FPU code 2-5x slower, code that misses the
guest TLB 7-25x slower (each refill is an exception). QEMU goes on using up
to 1024 entries that the guest's TLB replaced, so only code that goes through
more than about 8 MiB takes those refills; ``-global mips-cpu.tlb-shadow=off``
has them all taken.

The ``ips`` plugin caps the instruction rate (it only slows QEMU down):

.. code-block:: shell

   qemu-system-mipsel ... -plugin plugins/libips.so,ips=1030m

Instructions per CPU clock measured on the silicon:

======================== ================== =============
Code                     XBurst1 (T21, T31) XBurst2 (T41)
======================== ================== =============
ALU loop                 0.90               1.31
qsort                    0.74               0.71
unaligned copy           0.52-0.57          0.68
dependent floating point 0.27               0.66
======================== ================== =============

For typical integer code, ``ips`` = 0.74 x the CPU clock: T31X (1392 MHz)
1030m, T41NQ (1400 MHz) 1000m, T20X or T21N (about 860 MHz) 640m.

The two cores of the T40, T41 and A1 see each other's memory accesses in
program order, as on the silicon; fencing the host for that costs those
SoCs about 10 % of their speed.

Watchdog
--------

Each part's TCU watchdog resets the machine as its silicon does, as a
T20X, T21N, T23N, T30X, T31X, T32LQ, T40N, T41NQ and a T33L were measured
to. It counts what TCSR selects: RTC_EN at EXCLK/512 (OPCR's ERCS left 0),
PCLK or EXTAL (the T32 and T33 have no EXTAL input), or with none selected
it stands; TSR's WDTS stops it. A T20, T21, T23, T30, T31, T40 or T41
counts on with TCER clear, which then only holds the reset back; a T32's
and T33's count stands. A T21, T23, T30, T31 or T40 resets only as its
count reaches TDR, so a TDR written below the count waits for the 16-bit
counter to wrap round to it. A T32, T33 or T41 resets at its next count
with TDR at or below it, which on a T33 a clear (TCSR bit 10) written
straight after prevents and on a T32 or T41 does not: their clear lands
at the next count. A T41's WDTS holds the count only until TDR is written:
the count then runs on from where it stood, a clear written while it was
held is dropped, and TCNT reads the held count until TSCR; without a TDR
write it stays held, and such a clear lands as TSCR lets the clock run.
The vendor kernel's restart depends on that: it stops the watchdog, then
writes a clear, TDR 0x100 and TCER without letting WDTS go, and a T41NQ is
reset 0x100 counts after the last feed. The T32's and T33's TCNT takes no
write: their vendor kernels feed them through TCSR bit 10.

The TCU's channels count RTC_EN at the same EXCLK/512. RSR (CPM 0x08)
reads 0x1 after power-on; a watchdog reset adds 0x2 and keeps the rest,
and both stay until software writes them clear, as a T20X, T31X and T40N
read it.

A reset is QEMU's watchdog action: ``-action watchdog=none``, ``debug`` or
``pause`` keeps the machine running instead and logs the bite, for a guest
whose feeding falls behind where QEMU runs its code slower than the chip.

L2 cache and the AI engine's SRAM (T40, T41, A1)
------------------------------------------------

The T40, T41 and A1 share one on-chip SRAM between the L2 cache and the
AI engine: CCU MSCR bits 12:10 give the L2 its share (1 = 128 KiB, 2 =
256 KiB, 3 = 512 KiB, 4 = 1 MiB) and the NNA's ORAM is the rest, from
0x12600000 plus that share. Each MSCR write moves the ORAM window and
every core's Config2 (the L2 geometry Linux and U-Boot read), as on a
T40XP, T41NQ and A1N, whose bootroms leave MSCR at 0x00000c00, 0x02000800
and 0x02000c10. The SRAM is 1 MiB on the T40 and A1, and 512 KiB on the
T41, which shows it twice in its window. The NNDMA addresses it by offset,
the L2's share included: AI code built for a 128 KiB L2 that writes there
on a T40 left at 512 KiB corrupts the cache on silicon, and the model logs
a guest error.

The engine's QSUM command hands back its 8 output pixels in the order
registers 0x48 and 0x49 give: nibble k names the pixel that place k takes,
0x3210 and 0x7654 from reset. Venus 0.1.2.5 writes 0x5410 and 0x7632 for a
layer with 8-bit outputs and no table. Checked against silicon with that
order and the reset one: a ReLU6 YOLOv5n gives a T41NQ's three heads byte
for byte, Ingenic's personvehiclepetDet finds the T41NQ's objects and the
T40's yolov5s gives a T40XP's outputs. Not checked on a part: any other
order, bit 3 of a nibble, and whether the order also holds for the sums
NNDRD 0x00 to 0x0f read. ``ingenic-nna-test`` reads marker pixels back in
both orders.
