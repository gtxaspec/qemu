..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _ingenic-ethernet:

Ingenic Ethernet
================

The T-series MAC and the PHYs behind it.

Writes the T-series MAC misses
------------------------------

The DWC MAC of the T10 to T41 (0x134b0000) moves a write to its
configuration register (+0x0) into its transmit and receive clocks. The
databook asks for four of those clocks between two writes to one register,
160 ns at 100 Mbit/s and 1.6 us at 10. Ingenic's 4.4 driver changes the
register 14 times in a row when the interface comes up. On a T41LQ 43 of
500 such starts left the interface dead although every register read right.
The registers of 56 dead starts, those and others:

.. list-table::
   :header-rows: 1

   * - dead starts
     - the MAC without
     - seen as
   * - 43 of 56
     - TE and RE
     - DMA status 0x00260404 for good, the first frame's descriptor still
       owned
   * - 13 of 56
     - RE
     - frames go out, the receive cursor stays at the ring's base

Writing the value the register already read brought 11 of 11 back, and a
driver that writes it once had 0 dead of 200. A T40XP and a T31X had none
in 100. RE was missing in all 56, so once a write is missed the rest of the
run is missed too. The four clocks are no sharp limit: each start begins at
10 Mbit/s with writes closer than 1.6 us, and nine in ten work.

A guest's writes come 0.3 to 1 us apart. Four clocks as a rule would never
bite at 100 Mbit/s and would kill every start at 10, so by default no write
is missed. ``-global ingenic-gmac.mac-sync-ns=5000`` turns it on for writes
that close, with a chance of ``mac-sync-loss`` in 1000 (default 1000) for
each write to begin a loss, drawn from ``mac-sync-seed``. That the frame
filter (+0x4) behaves alike is assumed; no other register does it here.
A MAC that missed only the speed bit would stay at 10 Mbit/s on a 100 Mbit/s
link; on the board that may be some of the 13, while here frames still pass.

The Ethernet PHY as a chip of its own
-------------------------------------

The GMAC model carries the PHY on its MDIO bus (address 0). Its state is a
chip's: by default a SoC reset restores it, a pad of the SoC can hold it in
reset, and it can be the one that gives the MAC its clock. Nothing here
changes a guest that boots, reboots and brings its link up again today; each
switch below is for testing a driver against a board wired otherwise.

.. list-table::
   :header-rows: 1

   * - property (``-global ingenic-gmac.``)
     - default
     - meaning
   * - ``phy``
     - on
     - a PHY answers at MDIO address 0; off: no PHY, reads give all ones and
       SWR never finishes
   * - ``phy-id``
     - ``0x00000128``
     - registers 2 and 3; ``0x001cc816`` selects the RTL8201F model below
   * - ``phy-keep``
     - off
     - the PHY keeps its registers across a SoC reset (a board with no reset
       line from the SoC); off: a SoC reset restores them
   * - ``phy-reset-pad``
     - none
     - the SoC's GPIO pad (port \* 32 + bit, PB28 is 60) that drives the
       PHY's reset line; T31 and T40 family SoCs only; an error if it names
       no pad; the pad must serve nothing else
   * - ``phy-reset-level``
     - 0
     - the level on that pad that holds the PHY in reset (0: active low).
       Going to it resets the PHY; while held the PHY answers MDIO with all
       ones and ignores writes
   * - ``phy-clock``
     - off
     - the PHY gives the MAC's clock: a software reset (DMA bus mode SWR)
       written while the PHY is powered down (BMCR bit 11) or held in reset
       resets the MAC and leaves SWR set until the PHY is back; off: it
       completes at once

A PHY in power-down (BMCR bit 11) or held in reset drops the link (BMSR bit
2) and the MAC receives nothing, as on both bench boards.

Measured on the bench (12-27, thingino images, no flash written):

.. list-table::
   :header-rows: 1

   * -
     - T31X, Vanhua Z55I
     - T41LQ, Vanhua T55A
   * - PHY ID at address 0
     - ``0x00000128`` (not identified)
     - ``0x2000a140``, a DP83825I
   * - BMCR bit 11 set, then SWR
     - stays set, ``0x00020101``; clears at once with the PHY up
     - clears at once, ``0x00020100``
   * - so the PHY gives the MAC's clock
     - yes: ``phy-clock=on``
     - no
   * - BMCR at ifdown (Linux 3.10 / 7.4)
     - ``0x0000``, no power-down
     - stays ``0x3100``, no power-down
   * - PHY registers after ``reboot -f``, read at U-Boot's prompt
     - defaults (BMCR ``0x1000``, ANAR ``0x11e1``; had been ``0x1800``,
       ``0x1da1``)
     - defaults (BMCR ``0x3100``, ANAR ``0x01e1``; had been ``0x3900``,
       ``0x0da1``)
   * - also after U-Boot's ``reset``
     - defaults
     - not run
   * - a reset GPIO in the kernel
     - none (``CONFIG_JZGPIO_PHY_RESET`` unset in thingino's 3.10)
     - none (no reset-gpios in the devicetree)

So on both boards a restart brings the PHY back to its defaults, which is
the default here. It is not known whether the PHY's reset line is the SoC's
reset or U-Boot pulses a pad: the ISVP devicetree of the lab's U-Boot tree
names PB28 (active low) for the T31, and PB28 is a GPIO output driven high on
the Z55I, but pulling it low from Linux for a few milliseconds did not change a
PHY register there, so it is not shown to be the PHY's reset on that board.
In thingino's profiles the T41 Ethernet boards' devicetrees (4.4) carry the
``ingenic,rst-gpio`` line commented out, with the MAC giving the PHY a 50 MHz
clock; only the ``qemu_*`` test profiles name a reset pad (PB26 on the T32 and
T33, PC7 on the T40). The T31 3.10 builds have no reset pad either. A PHY that
survives a restart, or a driver that leaves it powered down, is
not on the bench: ``phy-keep`` and ``phy-clock`` model them for the driver
tests. A board a driver powers the PHY down on, where the PHY gives the
clock and keeps its state, would lose its link after a reboot that way (SWR
left set while the PHY is down); none of the thingino profiles measured does.

PHY IDs
~~~~~~~

.. list-table::
   :header-rows: 1

   * - ID
     - chip
     - model
   * - ``0x001cc816``
     - Realtek RTL8201F/FL/FN (also the T21's own PHY and the EZVIZ CS-MY3's)
     - paged, below
   * - ``0x2000a140``
     - TI DP83825I (a T41LQ, measured)
     - its registers store what is written; none of its own
   * - ``0x00000128``
     - what the Z55I's PHY reads; the model's default
     - stores what is written
   * - ``0x02430c54``
     - IC Plus IP101A/G (the ISVP boards' PHY, by the ID Linux's driver
       lists)
     - stores what is written

SR8201F and other Realtek-compatible parts: no public datasheet with an ID
was found, so none is listed.

RTL8201F
~~~~~~~~

Selected by ``phy-id=0x001cc816``, from the public datasheet rev 1.4. Register
31 selects a page (bits 7:0); registers 16 to 31 are per page, 0 to 15 are
common. Page 0 and the pages the datasheet gives have their reset values; the
other pages store what is written and read 0 at first (the EZVIZ's kernel
writes page 1 register 17, "MDI amplitude").

.. list-table::
   :header-rows: 1

   * - page, register
     - content
     - reset
   * - 0:0 BMCR
     - a write of bit 15 resets it, the page 4 and 7 registers below too
     - ``0x3100``
   * - 0:1 BMSR, 0:2, 0:3, 0:5, 0:6
     - read only
     - ID ``0x001c``, ``0xc816``
   * - 0:4 ANAR
     - bits 15, 13, 11, 10 and 8 to 5 are writable, 4:0 read 00001
     - ``0x01e1``
   * - 0:24 PSMR
     - power saving, stored
     - ``0x8000``
   * - 0:28
     - fibre mode, auto MDIX, stored
     - ``0x0006``
   * - 0:30
     - interrupt flags: link change (bit 11) is set when the link changes,
       read clears
     - 0
   * - 4:16
     - EEE capability enable, stored
     - ``0x3300``
   * - 7:16 RMSR
     - RMII mode setting (bit 3 RMII, 12 clock direction, offsets), stored
     - ``0x0ff2``
   * - 7:17
     - customised LEDs, stored
     - 0
   * - 7:18
     - EEE LEDs, stored
     - 0
   * - 7:19
     - interrupt masks, WoL enable (bit 10), LED select, stored
     - ``0x0030``
   * - 7:20, 7:24
     - MII TX isolate, spread spectrum, stored
     - 0

Registers are storage only: the LEDs, the interrupt pin, WoL and the RMII
timing do nothing. The Wake-on-LAN register map is in a separate Realtek
application note, so none of it is modelled. The T21's own PHY keeps its
vendor register 0x18 power bit on page 0.
