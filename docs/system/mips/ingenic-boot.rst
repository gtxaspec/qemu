..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _ingenic-boot:

Ingenic flash and boot ROM
==========================

The SPI NOR and SPI NAND flashes, and how the machines start from them.

SPI NOR
-------

The NOR part follows the image: an image of exactly 8 MiB is a W25Q64
(EF 4017), otherwise the smallest of 16, 32 and 64 MiB that holds it,
answering RDID as a W25Q128, GD25Q256 or W25Q512. The part ignores the
address bits above its size, so a read, program or erase beyond the end
lands at the address modulo the size, and a read running off the end
continues at 0. Firmware that
only knows the chip its board shipped with gets that one with ``jedec-id``,
as datasheets print the ID: ``-global ingenic-a1-sfc.jedec-id=0xc22019``
(a Macronix MX25L25645G) on the T40, T41 and A1,
``-global ingenic-t31-sfc.jedec-id=...`` on the XBurst1 machines.

The T40, T41 and A1 NOR also answers the GigaDevice block protection that
the 4.4 ``sfc-nor`` driver exercises at probe: with SR3.WPS set every 4 KiB
sector (64 KiB blocks, 4 KiB in the first and last 64 KiB) powers up locked
and a program or erase of a locked one is ignored, until ``0x39`` unlocks it
(``0x36`` locks, ``0x3d`` reads the lock, ``0x7e`` and ``0x98`` lock and unlock
all). The extended address register (``0xc5``, ``0xc8``) is stored and read
back but does not change addressing, which the 4-byte mode makes moot.

SPI NAND
--------

``nand-id=0xc851`` puts a GigaDevice GD5F1GQ5UE (128 MiB) on the flash
controller in place of the NOR: ``-global ingenic-t31-sfc.nand-id=0xc851``
on the XBurst1 machines (T10 to T33), ``-global ingenic-a1-sfc.nand-id=0xc851``
on the T40, T41 and A1. ``nand-part`` names the part instead (any of the
SPI NAND parts thingino's U-Boot and vendor kernels carry, such as
``W25N01GV`` or ``MX35LF1GE4AB``), with its ID, geometry, planes, ECC status
bits and timing; ``nand-blocks`` overrides its size in blocks. The image
holds the page data back to back, as thingino's and Ingenic's NAND images
do; ``nand-layout=raw`` takes a programmer's dump instead, each page
followed by its spare area. Pad the image to the chip size with 0xff, or
what the guest writes past its end is lost when QEMU exits.

Reads, programs and erases keep the chip busy for the part's tRD, tPROG
and tBERS (``nand-busy=off`` ends them at once). ``nand-bad-blocks=3,40``
marks blocks bad (the factory marker; they also fail erases and
programs), ``nand-erase-fail-blocks=7`` fails the erase of the blocks it
lists and nothing else, as a worn block does on silicon, so that the
driver's own bad-block marker program still lands (it replaces its list;
an empty one clears it), and ``nand-ecc-correctable`` and
``nand-ecc-uncorrectable`` take lists of pages whose reads report corrected
or uncorrectable bit errors until their block is erased. All four can also
be set while the guest runs, with
``qom-set /machine/soc/sfc nand-bad-blocks 7`` in the monitor.

.. code-block:: shell

   head -c $(( (128 << 20) - $(stat -c %s fw.bin) )) /dev/zero | tr '\0' '\377' >> fw.bin
   qemu-system-mipsel -M ingenic-t41 -m 128M -display none \
       -global ingenic-a1-sfc.nand-id=0xc851 \
       -drive file=fw.bin,format=raw,if=none,id=flash0 \
       -serial null -serial stdio

Boot ROM and secure boot
------------------------

Without ``-bios`` the machine loads the SPL from the flash image itself.
With ``-bios`` it runs a chip's real 32 KiB boot ROM instead (mapped at
0x1fc00000, the CPU starting at 0xbfc00000, its clock 24 MHz until the
SPL sets the PLLs), which boots as the chip does: from the source its
boot-select pads pick, then through its secure boot when the eFuse turns
it on. The pads are PC's (the T20's too: its ports are 0x100 apart and the
select is at 0x10010200), set with ``-global ingenic-gpio.in-pc=<mask>`` (see :ref:`Test inputs <ingenic-test-inputs>`): ``0xfffffffd``
(PC1 low) boots from SPI NOR, falling back to the SD card when the flash
holds nothing to boot, and ``0xfffffffc`` (PC1 and PC0 low) boots straight
from the SD card.
``ingenic-gpio.pinval=<mask>`` sets every port's pads at once: with
``0xfffffffd`` PA1, PB1 and the rest read low too, whatever the board wires
to them.

Secure boot is off unless the eFuse says otherwise:

.. list-table::
   :header-rows: 1

   * - SoC
     - Security fuse
     - Key hash
   * - T10 to T33 (``ingenic-t31.``)
     - ``efuse-security=`` is word 4; bit 16 turns secure boot on (a T32NQ
       with it on reads 0x21030000, a T31X 0x01000000)
     - ``efuse-keyhash=``, words 16 to 23
   * - T40, T41 (``ingenic-t40.``)
     - ``efuse-security=`` (a T40N and T40XP read 0x01010000, the default; a
       Wyze Cam 4's T41NQ 0x00000003)
     - ``efuse-keyhash=``, at 0x280

The key hash is the SHA-256 of the 256-byte RSA modulus the vendor's SPL
carries at 0x300, 64 hex digits. With it fused the ROM hashes the SPL
on the SHA engine and checks its RSA-PSS signature on the RSA engine,
both modelled, and boots it only if they match. A ROM that refuses an
SPL stops: the T31's blinks PB23 and PB24, and the T32's prints a code on
UART1 for each attempt (2349 accepted, 234b key hash mismatch, 234f bad
signature). On the T32, ``efuse-fdekey=`` sets words 40 to 47, the key its
vendor's dm-crypt reads.

A T31LC leaves the factory with secure boot on, so only Ingenic's signed
SPL boots it. That SPL also starts the T31's RISC-V core (``-R`` runs it,
see :ref:`Zeratul fast boot <ingenic-fast-boot>`) with a firmware that loops
for as long as the chip runs, watching the ISP's three output sizes and
the encoder: above 2304x1296 it gates the ISP's clock (CLKGR bit 23),
and when bit 28 of the encoder's 0x13208200 is set, the encoder's (CLKGR1
bit 0). A T31LC image, its own key fused:

.. code-block:: shell

   key=$(python3 -c "import hashlib,sys; print(hashlib.sha256(open(sys.argv[1],'rb').read()[0x300:0x400]).hexdigest())" t31lc.bin)
   qemu-system-mipsel -M ingenic-t31 -m 64M -display none \
       -global ingenic-t31.soc-variant=t31lc \
       -bios t31_bootrom.bin -global ingenic-gpio.in-pc=0xfffffffd \
       -global ingenic-t31.efuse-security=0x01010000 \
       -global ingenic-t31.efuse-keyhash=$key \
       -drive file=t31lc.bin,format=raw,if=none,id=flash0 \
       -serial null -serial stdio

A T31LC camera's sensor is the firmware's own choice: its sinfo module
probes its list in order (a mis2008 at 0x30 first, an os02g10 at 0x3c
among the last), so add the one the board carries with
``-device image-sensor,model=<sensor>,bus=i2c0`` or the ISP gets no frames.
A Jooan's firmware takes either of those two and streams two H.264
channels (1920x1080 and 640x360) with each.

Linux gates the static memory controller's clock (CLKGR0 bit 0, the A1's bit
7) on the parts whose kernel names it, and with it the bootrom: ``devmem 0x1fc00000`` then reads one and the same word at every address, as on the
chip. Clear the bit to read the ROM.

A T33L camera's own flash boots the same way, through the T33's bootrom.
Give it its chip's ID (eFuse words 0 to 2, 24 hex digits), its board's
inputs and its sensor, and run its TNPU core (``-N``, see
:ref:`ingenic-fast-boot`). PC1 low
boots from NOR; its factory-reset key, PA22, is active high and held low
by the board, so with every pad high the app takes it as held and resets
itself. The app feeds the watchdog only while its person detector, on the
TNPU, answers.

.. code-block:: shell

   ./qemu-bsp.sh -i t33l.bin -M ingenic-t33 -V t33l -m 64M -N -E "-bios t33_bootrom.bin \
       -global ingenic-t31.efuse-chipid=<24 hex digits> \
       -global ingenic-gpio.in-pc=0xfffffffd -global ingenic-gpio.in-pa=0xffbfffff \
       -device image-sensor,model=cv2005,bus=i2c0"

The hash engine (0x13480000) sits behind CLKGR0 bit 18 (SC_HASH) on a T31:
the bootrom leaves it set, and while it is set every offset reads
0x00108001 and takes no write, as on a T31X. Open, a block written with no
INIT starts from the SHA-256 IV, +0x14 and +0x1c read 0xdeadbeef, and a
store to +0x1c does nothing. The other parts have the registers but no gate
(measured on a T31X only).

On a T40 the 256 bytes at 0x1000f000, below GPIO port A, read 0 and drop
stores with no fault and no log, as on a T40XP; a T41 is not measured and
still faults the load.

Above the RAM and its aliases (from 0x30000000 on the T20 to T33, from
0x20000000 on the T40 and T41) up to 0xffffffff nothing answers on silicon
and a load never takes a bus error; it returns stale bus data. The model
reads 0 there and drops stores, under the RAM, its aliases and a T32LQ's
mirrors. Below 0x20000000 the unmapped windows are unchanged.
