..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _ingenic-sd:

Ingenic SD card
===============

``-drive file=card.img,format=raw,if=sd`` puts a card in the first slot
(MSC0); a second such drive goes in MSC1. A vendor kernel does not look
for a card until the socket's switch says one is in: its board data names
a card-detect GPIO, low while a card is in, and the driver waits on that
pin. A machine with a card drive wires the switch to the card-detect pin
of the part's reference board in the vendor kernel, which a stock kernel
uses unless its camera's board moved the switch:

.. list-table::
   :header-rows: 1

   * - Machine
     - Card-detect pin
     - Reference board
   * - ``ingenic-t10``, ``ingenic-t20``, ``ingenic-t23``, ``ingenic-t30``,
       ``ingenic-t31``
     - PB27 (59)
     - Mango, Bull, Pike, Monkey, Swan
   * - ``ingenic-t21``
     - PB20 (52)
     - Turkey
   * - ``ingenic-t32``, ``ingenic-t33``
     - PB28 (60)
     - Goat
   * - ``ingenic-t40``
     - PC6 (70)
     - Shark
   * - ``ingenic-t41``
     - PB27 (59)
     - Marmot (Tomcat has PB26)
   * - ``ingenic-a1``
     - PC11 (75)
     - Calf

Many cameras put the switch on another pin, and then the kernel still
sees no card (``jzmmc_v1.2 jzmmc_v1.2.0: register success!`` and no
``mmc0: new ... card`` after it). Name the camera's pin with ``sd-cd``, a
property of the SoC (``ingenic-t31.`` for T10 to T33, ``ingenic-t40.`` for T40
and T41, ``ingenic-a1.``), as a port and bit or as the kernel's GPIO number,
32 \* port + bit:

.. code-block:: shell

   qemu-system-mipsel -M ingenic-t23 ... \
       -drive file=card.img,format=raw,if=sd \
       -global ingenic-t31.sd-cd=PB29      # or 61

``sd-cd=none`` wires the switch to no pin, for a board without one or one
whose pin reads high with a card in (set that level with ``in-pb``,
:ref:`ingenic-test-inputs`);
``auto``, the default, is the table above. The pin has to be the one the
guest kernel waits on: a 3.10 kernel has it in its board file
(``GPIO_MMC_CD_N``), a 4.4 one in its device tree (``ingenic,cd-gpios`` of
``msc0``), thingino in ``gpio.mmc_cd`` of the camera's ``thingino.json``. For a
stock image without its sources, boot it and ask the GPIO which pins the
kernel made interrupts of: the card-detect pin is one of the few, on the
port the board data would have it (port B on most cameras):

.. code-block:: shell

   (qemu) qom-get /machine/soc/gpio int-pb
   536870912                               # 0x20000000: PB29

A vendor dump's pin is often not the reference board's: a T23 camera needed
PB17, where the default is PB27. The
:ref:`pin trace <ingenic-pin-trace>` finds it from one
boot: start with ``-chardev file,id=gpiotrace,path=gpio.jsonl -global ingenic-gpio.trace=gpiotrace`` and look in ``gpio.jsonl`` for the line with
``"fn":"irq"`` whose ``t`` falls where the MMC driver probes (``jzmmc`` on the
console): the ``pin`` it names is the one for ``sd-cd``.

The switch only pulls the pad low for a guest that reads it: a pin the
guest drives as an output is not disturbed.

The pin follows the card: the monitor's ``eject sd0`` lets it go high and
``change sd0 card.img raw`` pulls it low again, which a kernel takes as a
card removed and inserted. Without a card drive the machine has no socket
and no pin is wired.

eMMC and SD NAND
----------------

A slot can hold a soldered eMMC instead: ``msc0=emmc`` for the first,
``msc1=emmc`` for the second, as a machine option, with its contents in the
``if=sd`` drive of the same ``index``::

    qemu-system-mipsel -M ingenic-t41,msc0=emmc \
        -drive file=emmc.img,format=raw,if=sd,discard=unmap ...

It is an eMMC 5.1 part of the drive's size (above 2 GiB a multiple of 512
bytes, as on hardware it is then addressed by sector), with TRIM, DISCARD,
a cache and HS200 and HS400 in its EXT_CSD; how wide and how fast the bus
runs is the host's choice. ``discard=unmap`` lets what the guest trims
leave the image. An eMMC has no socket, so no card-detect pin moves; a
kernel set up for a socket watches that pin all the same and then needs
``sd-cd=<pin>``, as for a card. It cannot be ejected.

- ``-global emmc.ext-csd-rev=7`` makes it a 5.0 part, which the thingino
  3.10 kernel of the T10 to T31 needs (it refuses revision 8); 5 is a 4.41
  part.
- ``-global emmc.boot-partition-size=4M`` adds the two boot partitions, and
  ``-global emmc.rpmb-partition-size=128K`` an RPMB partition. They come
  from the start of the image (boot 1, boot 2, RPMB, then the user area).
- ``-global emmc.boot-config=8`` sets the EXT_CSD's PARTITION_CONFIG.

An SD NAND (an SD card soldered to the board) answers as a card: give the
``if=sd`` drive alone, with ``sd-cd=none`` for a board without a switch.

Host I/O errors
---------------

A read or write that fails on the host reaches the guest as a failed
transfer, on an SD card or an eMMC. The card sets CARD_ECC_FAILED for a
read and ERROR for a write; SDHCI and the SigmaStar FCIE report a data
timeout or CRC error, the MSC a data CRC error. The blocks before the failed
one are transferred. blkdebug injects one:

.. code-block:: shell

   -drive "if=sd,format=raw,file=blkdebug:errors.conf:card.img"

::

   [inject-error]
   event = "none"
   iotype = "read"
   sector = "200000"

The drive's ``werror=`` and ``rerror=`` are refused for ``if=sd``; with
``if=none`` they are accepted and have no effect, and the VM is never
stopped.
