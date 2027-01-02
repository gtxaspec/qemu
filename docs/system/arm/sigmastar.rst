..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _sigmastar:

SigmaStar Infinity6C boards (``ssc377``, ``ssc377d``, ``ssc377de``, ``ssc377qe``, ``ssc378de``, ``ssc378qe``)
=============================================================================================================

``qemu-system-aarch64`` has the SigmaStar Infinity6C machines, one per part:

============ ======== ===================== =======
Machine      Part     DRAM (in the package) Package
============ ======== ===================== =======
``ssc377``   SSC377   64 MiB                QFN88
``ssc377d``  SSC377D  128 MiB               QFN88
``ssc377de`` SSC377DE 128 MiB               QFN128
``ssc377qe`` SSC377QE 256 MiB               QFN128
``ssc378de`` SSC378DE 128 MiB               QFN128
``ssc378qe`` SSC378QE 256 MiB               QFN128
============ ======== ===================== =======

Each is one Cortex-A35 (r1p0) that runs AArch32 only, as the part does,
with no crypto extension and CRC32 present. Around it: a GICv3 behind
SigmaStar's own interrupt controller, the RIU register window at
0x1f000000, the PM timers and watchdog, three UARTs (UART0, the first
``-serial``, is the console), the FSP with its flash (``-drive if=mtd``: a
SPI NOR, or a SPI NAND when the image starts with a NAND SNI), the BDMA,
the EMAC and its PHY (the first ``-nic``), the SD hosts (``-drive if=sd``;
the card at ``index=1`` is in the slot of
:ref:`the chip's own boot ROM <sigmastar-the-chips-own-boot-rom>`), the USB host, the
RTC, the crypto engine (its RSA only in a build with GMP), three I2C
masters, the MIU MMU, the command queues, the video input
(VIF, ISP, scaler) fed by the image sensor model, the H.264, H.265 and
JPEG encoders, and the audio codec's capture DMA. The IPU computes the
networks that the vendor's compilers S1.0.1 and S1.0.9 made
(:ref:`The neural networks <sigmastar-the-neural-networks>`). ``-m`` takes a power of two
from 1 to 256 MiB in place of the part's own size. The map and the state
of each block are in
``contrib/ingenic/devices/sigmastar/``; the header of
``hw/arm/sigmastar-i6c.c`` has the map with the RIU banks.

Booting a Thingino image
------------------------

From a flash image, through the whole boot chain:

.. code-block:: shell

   cp camera-flash.bin flash.bin       # a copy: QEMU writes to it
   qemu-system-aarch64 -M ssc377d -nographic \
       -drive if=mtd,format=raw,file=flash.bin \
       -nic user,hostfwd=tcp:127.0.0.1:8080-:80

With a flash drive and neither ``-kernel`` nor ``-bios``, the machine does
what the boot ROM does for SPI NOR, the cameras' boot type: it copies the
IPL from the flash into the IMI SRAM and starts it in Monitor mode. The
IPL, IPL_CUST and U-Boot then run from the image as on the part, so the
image has to hold them where a camera's flash does. Only a SPI NOR boots
this way: with a SPI NAND the machine says that booting from it is not
modelled, and the NAND serves a kernel started with ``-kernel``. ``-bios``
loads a raw image into the IMI and starts it the same way, or runs the
chip's own boot ROM (see
:ref:`The chip's own boot ROM <sigmastar-the-chips-own-boot-rom>`); it does not go with
``-kernel``.

With ``-kernel``, the kernel starts directly, in Secure SVC as the vendor
boot chain leaves it, after the Secure set-up the IPL would make; the
flash image then needs only the partitions the kernel mounts. A vendor
kernel takes its built-in command line and device tree (QEMU passes
ATAGs: no ``-append`` or ``-dtb``). Thingino's ``uImage`` holds an XZ stream
under the ``lzma`` type, which QEMU's uImage loader does not unpack, so
wrap the kernel again uncompressed, with the same load address and
entry:

.. code-block:: shell

   dumpimage -l uImage                  # Load Address and Entry Point
   tail -c +65 uImage | xz -dq > Image
   mkimage -A arm -O linux -T kernel -C none -a <load> -e <entry> \
       -n thingino -d Image uImage.raw
   qemu-system-aarch64 -M ssc377d -nographic -kernel uImage.raw \
       -drive if=mtd,format=raw,file=flash.bin -nic user

A kernel of the mainline port boots with its device tree:
``-kernel zImage -dtb sstar-infinity6c-ssc377d.dtb``.

More of the board: ``-drive if=sd,format=raw,file=sd.img`` puts a card in
the SD slot; ``-device image-sensor,model=gc4653,bus=i2c1`` puts a sensor on
the second I2C master, for the video input to run (another ``model=`` for
another camera), and with ``info=on`` the picture names the part, the mode
and the exposure it was taken at (see
:ref:`Text over the picture <ingenic-video-text-over-the-picture>`);
``-global sstar-bach.mic=tone:1000`` gives the microphone a test tone, as
for the Ingenic codec (see :ref:`Audio <ingenic-board-audio>`).

The sensors of the Infinity6C cameras Thingino runs, by the camera's
module, each with its board's machine; the frame rate follows the frame
length the SigmaStar driver writes, at its line rate:

.. list-table::
   :header-rows: 1

   * - Camera
     - Machine
     - ``model=``
     - Mode the driver runs
   * - Uvision MCF46D
     - ``ssc377d``
     - ``gc4653``
     - 2560x1440, 2 lanes
   * - Uvision MCL12D2
     - ``ssc377d``
     - ``imx335``
     - 2592x1944, 2 lanes, 123750 lines/s
   * - Uvision MCA85
     - ``ssc378de``
     - ``gc8613a`` (the GC8613 driver)
     - 3840x2160, 4 lanes, 67500 lines/s
   * - Uvision N803
     - ``ssc378qe``
     - ``imx415``
     - 3840x2160, 4 lanes, 67500 lines/s
   * - TP-Link Tapo C120
     - ``ssc377``
     - ``sc438hai``
     - 2688x1520, 2 lanes, 48000 lines/s

The gc8613a's SigmaStar mode (0x0114 = 0x03 at a line length of 800) is
looked up for the Infinity6C alone, so the Ingenic drivers' 4-lane mode,
which writes the same 0x0114, keeps its own rate.

No overlay is drawn. A guest sets up its on-screen regions (raptor's
timestamp, say) without an error, and the pictures come without them. The
privacy cover is not drawn either: with it turned on, the guest reports
privacy as on and the vendor module lists the cover region as attached,
and both streams still show the whole picture. So a test of either has to
look at a camera's picture, not at this machine's or at what the guest
says.

The guest's clock runs 0.4% fast (1.00405 measured over 100 s). QEMU's
generic timer counts whole nanoseconds, so a tick of the 6 MHz counter is
166 ns and not 166.67 (``gt_cntfrq_period_ns()`` in ``target/arm/cpu.c``). A
stream of 25 frames a second measures 24.90 by the guest's own timestamps.

The scaler writes no picture over 8192 pixels a side; its interrupts come
all the same. An encoder channel cascaded from another codes the picture
that one was given, as its command names it, and gets none if there is
none. A saved machine goes on where it was: the encoders finish the
picture in progress before the save, the video input, the command queues
and the audio capture run on after the load, and every H.264 or H.265
channel starts again with an IDR picture. A saved state that would take a
device outside its buffers is refused.

A stop (``stop``, a save, leaving QEMU) waits for the picture in progress
too, and the monitor answers after that. It is short at a camera's sizes,
but a picture too big for its buffer is coded again, up to four times, at
a coarser quantizer. Noise all over, as H.264 into a buffer of 100 bytes,
held a stop for 2 to 3 s at 3840x2160 and for about 20 s at 8192x8192.
H.265 took a third of that on one host core (two threads), and less on more.

.. _sigmastar-the-chips-own-boot-rom:

The chip's own boot ROM
-----------------------

``-bios`` with a file of exactly 32 KiB runs it as the chip's boot ROM, at
address 0 and again at 0x8000. The CPU starts at 0 in its reset state and
the machine does nothing in the ROM's stead: the ROM finds the IPL, loads
it into the IMI and starts it. A file whose bytes 4 to 7 are ``IPL_``, and
one of any other size, is a raw image for the IMI as above. A raw image of
exactly 32 KiB without that magic would be taken for the ROM: pad it by
four bytes.

This tree ships no ROM: it is SigmaStar's code. Read the one in a camera
of your own, as root on the camera, with BusyBox's ``devmem``, and make a
file of the words on the computer:

.. code-block:: shell

   # on the camera
   i=0; while [ $i -lt 32768 ]; do devmem $i 32; i=$((i + 4)); done > /tmp/rom.txt
   # on the computer
   python3 -c "import struct, sys; sys.stdout.buffer.write(b''.join(
       struct.pack('<I', int(w, 16)) for w in sys.stdin))" \
       < rom.txt > bootrom.bin

The ROMs read from cameras with an SSC377, an SSC377D and an SSC378DE are
the same file, and it starts on all six machines. It picks its source by
the boot type, which the straps set on a board and
``-global sstar-riu.boot-strap=`` sets here, for every reset:

.. list-table::
   :header-rows: 1

   * - Boot type
     - The ROM tries
     - Here
   * - ``0x0a02``, the default
     - SPI NOR, then USB
     - boots
   * - ``0x0a20``
     - SD, then SPI NOR, then USB
     - boots, see below
   * - ``0x4a00``
     - UART, then USB
     - boots, see below
   * - ``0x1a00``
     - USB
     - waits: the USB controller's device side is not modelled
   * - ``0x0a04``, ``0x0a10``
     - SPI NAND; SD, then SPI NAND
     - not tried
   * - ``0x0e08``
     - SD, then eMMC
     - stops: an eMMC's boot mode is not modelled

The ROM picks by the bits under the mask ``0x54be``. With any other value of
these, ``0x0a00`` say, it prints ``undefined! [HALT]`` and stops. Bit 0 is
secure boot, which a part with an empty OTP fails. Cameras read ``0x0a02``;
the others are that value with the bits under the mask changed, not read
on a board. The software after the ROM reads the boot type too: a vendor
kernel looks for its SPI NOR only with one of NOR's.

Without the ROM the machine itself knows SPI NOR alone. It takes ``0x0a02``
and ``0x0a20``, boots from the SPI NOR with either and looks at no card, and
refuses the other types. With ``-kernel`` it takes every type, as nothing is
booted from there: ``0x0a04``, say, for a vendor kernel with a SPI NAND.

From SPI NOR:

.. code-block:: shell

   qemu-system-aarch64 -M ssc377d -nographic -bios bootrom.bin \
       -drive if=mtd,format=raw,file=flash.bin -nic user

A flash without an IPL gets ``SPI HDR ERR`` on the console, and the ROM
goes on to wait for a USB host, for ever.

From an SD card, with the rest of the software in the SPI NOR:

.. code-block:: shell

   qemu-system-aarch64 -M ssc377d -nographic -bios bootrom.bin \
       -global sstar-riu.boot-strap=0x0a20 \
       -drive if=mtd,format=raw,file=flash.bin -nic user \
       -drive if=sd,index=1,format=raw,file=card.img

The chip has two SD hosts, each with pins of its own, and the ROM uses the
other one than the cameras: ``index=1`` is the ROM's slot, ``index=0`` the
cameras', which the kernel uses. So a camera's own slot is most likely not
one that the ROM can boot from (not confirmed on silicon). A card given
with ``-device sd-card`` and no ``bus=`` is in the cameras' slot; only
``-drive if=sd,index=1`` puts one into the ROM's.

The card holds the IPL in a file named ``IPL``, no extension, in the root
directory of a FAT16 or FAT32 file system, in the first partition of an
MBR (no GPT, and a file system with no partition table is not found). The
partition's type has to fit: 4, 6 or ``e`` for FAT16, ``b`` or ``c`` for FAT32.
On FAT32 the ROM looks only at the first cluster of the root directory, 16
entries on the card below: copy ``IPL`` first, onto a new file system. The
file is the start of a NOR image: what comes after the IPL in it does no
harm, but it must stay under 72 KiB, as the ROM loads all of it. To make
one:

.. code-block:: shell

   truncate -s 64M card.img            # QEMU wants a power of two
   printf '2048,,c\n' | sfdisk card.img
   mkfs.vfat -F 32 --offset 2048 card.img 64512
   head -c 64K flash.bin > IPL
   mcopy -i card.img@@1M IPL ::IPL

Without a card the ROM says ``E:CD``; with one that does not answer as an SD
card ``E:I``, with no partition table it can read, or no such partition in
it, ``E:F``, and with no such file ``NF`` and ``E:R``. It then goes on to the
SPI NOR. A file ``IPL`` that is not a whole IPL is the exception: the ROM
says ``HDR ERR`` or ``TAIL ERR`` and stops there, whatever the SPI NOR holds.
With a card that boots it says nothing. The IPLs seen read IPL_CUST, the
next stage, from the SPI NOR all the same.

The vendor's U-Boot looks for a card too, in the ROM's slot first, for an
upgrade file of its own. A boot card that also holds one may start that
upgrade, which writes to the flash (not tried).

Over UART0, the first ``-serial``:

.. code-block:: shell

   qemu-system-aarch64 -M ssc377d -display none -bios bootrom.bin \
       -global sstar-riu.boot-strap=0x4a00 \
       -drive if=mtd,format=raw,file=flash.bin -nic user \
       -serial unix:uart.sock,server=on,wait=off -monitor stdio

The host at the other end sends the boot stages as raw bytes, each as it
lies in a NOR image, and there is no handshake on the wire. It must send
each stage when it is asked for, not before: what comes too early is lost
or taken for a part of the wrong stage.

1. The IPL, a second after the start; the ROM says nothing until it has
   it, then ``IPL size:``. Without the IPL's magic in the first 16 bytes it
   says ``Uart HDR ERR``, and only a reset gives another try.
2. IPL_CUST, after the IPL's ``SPI ..M`` line.
3. U-Boot's uImage with its header, after IPL_CUST's banner.

A program need not guess: while a stage is waited for, the register at
0x1f200804 reads 0x10 (``xp /1hx 0x1f200804`` in the monitor), the length
of the header that comes first.

U-Boot then loads the kernel from the flash. A vendor kernel finds no SPI
NOR with this boot type, and panics for want of its root file system.

.. _sigmastar-the-neural-networks:

The neural networks
-------------------

The IPU reads a network from the command stream the vendor's driver
points it at, and computes it on the host's CPU, beside the machine.
Known are the operators a detector has: 3x3 and 1x1 convolutions,
depthwise 3x3, the addition of a second input, max pool, resize to twice
the size, concatenation and transpose, on an NV12 picture.

Five detectors gave a camera's output bytes, on four pictures each,
3,591,000 values. Three share one command stream of 87 layers and have
other weights, 3,118,500 values. The fourth, 157,500 values, has depthwise
convolutions and uses the engine's scratch memory. These are of the vendor's
compiler S1.0.1; the fifth, 315,000 values, is of S1.0.9, which adds in
three steps. One of the first three also ran on one picture with two
records of its page table exchanged, 259,875 values: this shows that a
record is taken at its command in the stream, and not when a page is first
needed. No other network, no other version of the compiler and no other
vendor's camera was compared.

These outputs leave open how the last step of an addition rounds a half, as
none comes up; whether the hardware looks at the number in a record's
command, as they always were in order; and what ten other bits of that
command say. The model refuses numbers out of order, and ignores the bits.

A job that can not be computed, one of a third compiler version among
them, ends like any other, with its done interrupt, and leaves its
outputs as they were: a guest then reads whatever the memory held.
``-d unimp`` says so, once a network, with the reason, and
``-trace 'sstar_ipu_*'`` shows every job and the time it took. A stream
that takes too long to read, or asks for too much memory or arithmetic,
is refused too: the longest that passes takes a second or so. So is one in
which a layer reads what no layer before it wrote, or not all of a tensor,
and one with a packet that no known stream has, or with another value in a
field that is the same in all of them, or that follows from others. A few
such rules are not checked, and fields that vary there and are not
understood are ignored; the head of ``hw/misc/sstar-ipu-net.c`` lists both.
So a network altered by hand, which no compiler wrote, can run and give
wrong values.

A camera computes a layer tile by tile, the model computes it whole. So it
checks that the tiles say the same as the whole: each has the input, the
padding and the place in the engine's memory that belong to it. About half
of the known layers write over some of their own input. The model reads all
of the input first, which is the same as long as no tile needs what an
earlier one of its layer wrote. A network in which one does is refused, and
so is one with a copy that reads what its layer wrote; no known network has
either.

A job takes 43 ms of the guest's time; cameras took 23 to 44 ms, by model
and unit. It takes longer if the host does: about 65 ms a picture for a
detector of either on one performance core of an i9-14900K. The driver gives
up after 3 s. ``-global sstar-ipu.delay-us=N`` sets the 43 ms. When a guest
sees the end of a job depends on the host's load, so with ``-icount`` two runs
may differ there, and record/replay may not follow a guest that uses the
IPU. With ``-icount shift=N,sleep=off`` the virtual clock does not wait for the
host, so the driver's 3 s are over before the network is computed, every
time.

Its qtests
----------

``tests/qtest/sigmastar-i6c-*-test.c`` check the machine's registers and
engines with no firmware. ``run-qtests.sh`` runs them with the Ingenic ones
(see :ref:`Building and testing <ingenic-building-and-testing>`). In a build with
libavcodec (``--enable-ingenic-vdec-avcodec``) the encoder's test also
decodes its H.264 and H.265 pictures and compares them with their sources.
One alone:

.. code-block:: shell

   QTEST_QEMU_BINARY=build/qemu-system-aarch64 \
       build/tests/qtest/sigmastar-i6c-regs-test --tap -k
