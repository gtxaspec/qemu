..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _ingenic-fast-boot:

Zeratul fast boot
=================

Ingenic's Zeratul SDK (Tassadar for the T32 and T33) boots battery
cameras fast: on a T31, T23, T32, T33 or T41 the SPL loads AE/AWB firmware
into a small RISC-V core, which runs the sensor and the ISP while Linux
loads, and the ISP driver then stops it and takes over its exposure and
white balance.

The core runs in ``qemu-system-riscv32`` (machine ``ingenic-t31-riscv``,
``ingenic-t23-riscv``, ``ingenic-t32-riscv`` for a T32 or T33,
``ingenic-t40-riscv``, ``ingenic-t41-riscv`` or ``ingenic-a1-riscv``), linked to
the SoC's QEMU over a UNIX socket.
``qemu-bsp.sh -R`` starts the two together:

.. code-block:: shell

   qemu-bsp.sh -i zeratul.bin -V t31zl -m 64M -R \
       -E "-device image-sensor,model=gc2053,bus=i2c0"

or by hand, the SoC's QEMU first:

.. code-block:: shell

   qemu-system-mipsel -M ingenic-t31,memory-backend=ddr -m 64M ... \
       -global ingenic-t31.soc-variant=t31zl \
       -object memory-backend-shm,id=ddr,size=64M \
       -chardev socket,id=rv,path=rv.sock,server=on,wait=on \
       -global ingenic-riscv.chardev=rv
   qemu-system-riscv32 -M ingenic-t31-riscv,socket=rv.sock -display none

The two share DDR, which must be a shared memory backend, and the T31
core's SRAM; everything else the core reaches (the sensor over I2C, GPIO,
the ISP, its timer and mailbox) is the SoC's model, across the socket. The
core's QEMU takes ``-gdb`` and ``-d`` as any does (``--riscv-args`` passes them
through ``qemu-bsp.sh``), and quits when the SoC's does. Stock Zeratul
firmware runs as the SDK's does: a 360 doorbell's (T31, sc4236), a
Wansview A1's and a Cinnado B6's (T23ZN, os02g10), and a eufyCam 3C's
(T41ZN, os08c10). So does a T32ZN image built with the Tassadar 2.0.0
SDK (gc2063) on its 3.10.14 kernel, whose prebuilt sensor objects are
built for it (on 4.4.94 the ISP driver oopses registering the sensor):

.. code-block:: shell

   qemu-bsp.sh -i ZRT_PRJ007ZN_GC2063.bin -V t32zn -m 128M -R \
       -E "-device image-sensor,model=gc2063,bus=i2c0"

The eufyCam's core first reads the light from a TI OPT3001 it bit-bangs
on I2C1's pads (PC19, PC20), and sets its first exposure from it. Give it
one with ``-device opt3001,bus=i2c1,lux=500`` (at 0x44; ``qom-set`` changes
``lux`` while it runs); without it the core sees 0 lux.

The Wyze Cam v3 Pro's speaker amplifier, an Awinic AW87559 (ID 0x5a, the
aw87xxx driver's pid_5a class), attaches with
``-device aw87559,bus=i2c3`` at 0x58. Its reset pin (``reset-pin``, SoC GPIO
63 = PB31 by default, -1 for none) holds it in reset while low: the address
does not ACK and the registers return to their reset values, until the
driver raises the pin. The registers keep what the driver's profile writes.

Two more I2C parts the stock eufy T40 firmwares look for (both attach with
``-device NAME,bus=i2cN``; ``qom-set`` moves their readings while they run):
the T86P2's TI TMAG5273 Hall sensor on i2c3 at 0x35 (``tmag5273``: ``x``, ``y``,
``z`` in mT, ``temperature`` in deg C, ``version=2`` for the 133/266 mT part; its
tmag5273 driver turns the X-Y angle into degrees) and the T8160's and
T8161's ambient light sensor on i2c2 at 0x53 (``ltr308als``: ``lux`` or raw
``counts``, which the firmware compares with 300000 and 500000; the firmware
never starts the ALS, so give ``active=on`` or it reads 0).

The cores run in machine mode and start at +0x80 from where the SoC boots
them (the T23's drops the low byte of the address it is given: a T23N
started at 0x01560080 when given that, and at 0x03ece080 for a vendor
image's 0x03ece000). They are three designs, told apart by the CSRs read on cameras:

================== ============= ======= =====================================
Core               SoCs          ISA     mvendorid, marchid, mimpid
================== ============= ======= =====================================
zero-riscy-like    T31           RV32IMC 0, 0, 0 (misa reads 0)
Victory0           T32, T33, T23 RV32IMC 0x129, 0x9203, 1 (T32); 0, 0, 0 (T23)
T41/A1 little core T40, T41, A1  RV32IM  0x4ee, 0x8000000c, 0x010a0202
================== ============= ======= =====================================

Each is a CPU model of its own (``ingenic-t31``, ``ingenic-victory0`` and
``ingenic-t23``, ``ingenic-t41-little``) whose CSRs read as they do on a
camera: the T31's misa, IDs and counters read 0, its mtvec reads where it
boots, and no CSR traps; Victory0 has U-mode and takes vectored traps
only, at a 256-byte aligned mtvec; the little core's misa reads 0x40000100
(I alone).

-  The T31's boots from where 0x1222100c says: its SRAM (0x12210000) from
   power-on, though DDR serves as well. It starts only if bit 0 of
   0x12221004 is set when the SPL releases it (0x12221008 = 0). Its vectors
   are laid out where it boots as PULP's zero-riscy lays them out:
   interrupt id N at +4N. An exception goes to the base, not to
   zero-riscy's +0x84 and +0x88. Its clock is the CPM's CLKGR0 bit 26;
   gated, the core stops and its registers read 0. As on zero-riscy, wfi
   does not wake while interrupts are off (mstatus.MIE clear).
-  The T23's boots in DDR, where its SPL copies it (0x12220004 says where),
   and sets its own vectors. Linux's stop is its software interrupt. The
   core's word in 0x0c is the host's interrupt 4, as the T32's. CCSR
   (0x00) keeps bits 0 and 5, reads bit 4 while the core runs and bit 3
   while it sleeps in wfi (a T23N reads 0x39 after writing 0x23, asleep);
   bit 2 (bus idle) stayed clear on a T23N, asleep or not, and so does the
   model's. Its
   block's clock is the CPM's CLKGR0 bit 26, as the T31's: gated, every
   word of the block reads 1 and drops writes (a T23N reads 1 at
   0x12220004, the one word measured), and the model leaves the core
   running. Bit 28, which the vendor loader opens before it releases the
   core, has no measured effect and none here.
-  The T32's (and T33's) boots in DDR too, where its SPL copies it
   (0x12220004 says where), while bit 31 of 0x122200f0 holds it. The
   host's word in 0x12220008 is its local interrupt 16, bit 0 of 0x12220030
   its software interrupt; its own word in 0x1222000c is the host's
   interrupt 4. It counts (0x12220010) at its clock, which the CPM's
   RISCVHCDR (0x9c) divides from APLL or MPLL, and reaching 0x12220018
   raises its timer interrupt. 0x12220028 mirrors the SoC's interrupt
   lines (the ISP's 29, the VIC's 30), which 0x12220020 lets through to its
   external interrupt. Its clock is the CPM's CLKGR0 bit 22.
-  The T41's runs from DDR at the reset address in 0x12a00004 (0 from
   reset) unless bit 31 of the CCU's 0x12200fe0 holds it: its SPL sets the
   bit, loads it, sets the address and clears the bit. It counts at
   500 MHz and sets its own vectors. A T41 Zeratul image may keep its
   rootfs on a second NOR flash: ``-drive file=...,format=raw,if=mtd,index=1``.
-  The T40's is the T41's, held from reset (0x12200fe0 reads 0x80000018 on
   a T40XP), its count still until it is released. No T40 firmware runs it
   that we know of, its Zeratul included, but a program loaded and released
   as the T41's SPL does runs as on a T40XP.
-  The A1's is the T41's. Its SDK (1.7.0) has no fast boot but a driver and
   a sample (``drivers/misc/sample_riscv_rotate``) that load a program into
   DDR and hand it pictures to rotate through the mailbox; the core's answer
   in 0x12a0000c is the A1's interrupt 2, and the sample's pictures come out
   as the driver expects.

The T32's, T33's and T32Pro's neural engine has a core of the T23's design
(misa 0x40101104, IDs 0), which the vendor's tnpu.ko (Magik's uranus) boots
and hands tasks. ``qemu-bsp.sh -N`` runs it in a second
``qemu-system-riscv32`` (machine ``ingenic-tnpu``), beside ``-R``'s core or
alone. Its control unit is at 0x12700000: bit 31 of 0xf0 holds it (from
reset), and released it starts at 0x04's address (its window, 0x12608000;
the T32Pro's, 0x150b0000) + 0x80. The host's word in 0x08 is its software
interrupt, its own in 0x0c the SoC's interrupt 0. It counts (0x10) at the
CPM's TNPUCDR (0x98) while bit 5 of 0x00 is set, and bit 3 of 0x00 says
it sleeps. The vendor's boot code and a task of ours run as on a T32LQ.
The tensor engine its tasks drive (the TNNA at 0x12500000, the CVA at
0x12b00000) runs in the core's own QEMU on the T32 and T33, so that a
layer's millions of stores do not each cross the link; the T32Pro's two
cores share the SoC's. The T33's engine is the T32's at half the pixel
width (Ingenic's pixel number bit 3, the T32's 4): 8 pixels a MAC, two
PIXEL_OUT registers, 16 KiB of F-RAM with narrower WFCW entries, as its
vendor library and models program it; the SoC tells a linked core which
it drives. Without ``-N`` no task completes: a stock app whose
person detection runs on the TNPU, such as a T33L's, waits on it for good,
and one that feeds its watchdog only while its detector answers (the
T33L's ``ovfs_core``) has the camera reset.

The firmware converges on the AE and AWB statistics the ISP model
computes from the scene the sensor model renders; Linux's ISP core gets
them too. Both are in linear light, as a T31's and a T41's are: AE's
luma with the scene's gamma undone, AWB's sums raw as well, the white
balance taken back out so that a grey is as an OS04D10 sees daylight, of
only the quads in the drivers' white region, as a T31X, a T40XP and a
T41NQ count them. On a sensor model that follows its exposure (the ``light``
option's list) the AE converges as on a camera, over
a few frames, and the drivers' AWB settles near that daylight (4300 to
4600 K on the Wyze Cam 3 and 4, T40 and Tassadar images). The T32's
Tassadar core processes 4 frames before it stops and hands Linux its EV
and AWB gains. The T40's and T41's AWB blocks sort a zone's quads into
luma bands as well. A core sees DDR again at 0x20000000, where its
firmware reaches the SPL's uncached pointers.

Once Linux has stopped it, a core does whatever its firmware does next,
as it would on the camera. The SDK's T31 firmware parks the core in wfi
with interrupts off, which costs nothing. A 360 doorbell's spins in place
and a eufy lock's acks the mailbox every 2 ms for good, so their core's
QEMU keeps a host thread busy for as long as the guest runs. Tassadar's
T32 kernel restarts its core into a second firmware at the top of rmem,
which polls the VIC every 100000 counts of a 900 MHz clock for a stop
command; each poll reads across the socket, so that one loads both QEMUs.
A T31 core reads its timer's count from its own clock rather than across
the socket, so its delays do not load the SoC's QEMU.

The firmware hands the VIC over stopped: it writes 0 and then 4 to
VIC_CTRL, and all ones to the interrupt clear. On the T23 and the T31 a
write of 4 stops the VIC, and the word then reads 0, which the tx-isp
drivers' error handlers wait for before they write 1 again; what a write
of 0 alone does is not measured and is no command here. A T31 frame that
the stop cuts does not end: no more of it reaches the core, which raises
no frame end for it. A vendor kernel requests the VIC's and the core's
interrupts before its handlers can serve them, and span or oopsed there
when the VIC ran on. Which of the firmware's writes ends the frame on a
T31X is not measured; the model ties it to the VIC's stop
(``ingenic-vic-stop-test``).

The T23's loader unpacks the kernel with the LZMA engine inside the IVDC
(0x132f0000), which the model holds to the states a T23N has. It unpacks
with CLKGR1 bits 3 (IVDC) and 0 (VPU) clear, bit 0 of the IVDC's 0x5c set
and the VPU divider (CPM 0x30) at the vendor loader's 0x60000002, MPLL / 3
or 400 MHz. With the divider as U-Boot's clock driver parks it,
0x60000000 or the bare MPLL, a run ends at status 0x7881 with nothing
written (a T23N writes wrong output), the words read 0x00007401 once it
is switched off, and ``-d guest_errors`` says ``ingenic-lzma: started with the VPU clock above 400 MHz``. The model's own choices, not measured: any
rate above 400 MHz counts as too fast, a shut gate reads 1 and drops
writes as the IVDC around it does, and a start with 0x5c bit 0 clear does
nothing, which is logged too (``ingenic-lzma-t23-test``).

A T32's two engines (0x131f0000, 0x131f8000) run on the TNPU's clock. A
T32LQ writes the right bytes only with TNPUCDR (CPM 0x98) dividing by 2 and
its bit 4 set, the vendor loader's 0x20000011; at other settings 8-byte
words land in their neighbours' places. A kernel module that sets the rate
alone leaves bit 4 as it finds it. The model writes the right bytes and
``-d guest_errors`` says so. The window is 32 KiB: a stream packed for a T41
(128 KiB) comes out wrong on both (``ingenic-lzma-irq-test``).

The VPU divider also decides whether a T23's ISP runs. A T23N whose first
frame reaches the ISP core with the divider at the bare MPLL (0x60000000,
1200 MHz) stalls whole: nothing more from the firmware or the MIPS core,
INTC source 30 pending, and only a power cycle brings it back. The model
stalls at a divider above 600 MHz: the first frame to reach the core
raises the VIC's status and stops every CPU until a reset, the linked
RISC-V core's too, and ``-d guest_errors`` says why:

::

   ingenic-isp: a frame reached the T23's core with the VPU divider (CPM 0x30) above 600 MHz: the SoC stalls; only a reset recovers

The CLKGR1 gates play no part. Measured on a T23N: at 0x60000000 it
stalls with the IVDC and VPU gates both shut, either one open and both
open under the Zeratul firmware, and with both open under a streaming 7.4
kernel; it runs at 0x60000002 with both gates open (0x5c bit 0 set or
clear), and at 0x40000002 with the VPU gate shut and with both shut. The
600 MHz line is the model's: the vendor Zeratul kernels stream at
0x40000001 (MPLL / 2), and the rates between 600 and 1200 MHz, which no
guest is known to set, are not measured and stall here. A divider no one
has written does not stall. The T31 has no such divider and was not
measured (``ingenic-isp-vpu-test``).

The T21's manual and kernel name a RISC-V clock gate and interrupt, and a
T21N has the T31's timer page at 0x12220000 and its control page at
0x12211000, but no SRAM, and its core never ran there. The T10, T20 and
T30 have none of it.

Without ``ingenic-riscv.chardev`` the T31's core is not run: once the SPL
releases it, ``ingenic-riscv`` counts frames into the result block in DDR
with the ISP core's own starting values and answers the driver's stop, so
a Zeratul T31 image still boots to its login (a T23 one boots without the
core's results):

.. list-table::
   :header-rows: 1

   * - Property
     - Default
     -
   * - ``ingenic-riscv.frame-rate``
     - 60
     - frames a second it counts
   * - ``ingenic-riscv.night``
     - off
     - night mode, as U-Boot's light sensor would set it
   * - ``ingenic-riscv.result-addr``
     - 0x03700000
     - the result block

The fast-boot SDKs check words Ingenic computes from the chip ID, and the
model computes them the same way for any ``efuse-chipid``:

.. list-table::
   :header-rows: 1

   * - Parts
     - Word
     - Value
     - Checked by
   * - T30Z, T31ZL/ZX/ZC, T31A, T23ZN/ZX, T32 and T32 Pro Z and V
     - 13
     - the chip ID's signature
     - the SPL (non-zero), libimp ("Invalid chip type" otherwise)
   * - T40, T41
     - 19
     - the signature
     - libimp, the SPL
   * - T23DL/DN, T32DL
     - 12, bits 23:16
     - a crc8 of word 0 (on the T23DL and T32DL 0x5a when that is 0)
     - libimp (and its clock limiter), the T23DL's SPL
   * - T33 Z, V and DL
     - byte 0x213
     - 0x80 \| a six-bit key of the ID
     - libimp, the SPL

A T30Z, a T31ZX (a Wyze Cam Pan v2) and a T23DL read so, word for word;
word 13 reads 0 on parts sold for other firmware (a T31X, a T23DL).
``-global ingenic-t31.efuse-word13=<n>`` sets word 13 on any of these SoCs.
A T23ZN's type word (0x13540238) reads 0x77771111, as on a camera, with
its word 13 non-zero.

A T20Z shows word 13 in its window too (0x13540234; a T20X reads 0 there),
and its stock SPL ("Ver:20180521-Pylon") takes the fast-boot path only when
it is non-zero, any value; at 0 it falls back to U-Boot and a normal kernel.
The model signs the model's chip ID there as on the other Z parts, which is
an assumption: the chip ID is not visible in a T20's window to check it
against. The fast-boot kernel (an od_cam application) oopses unless an
SC2235 answers at 0x30 on a bit-banged I2C bus on pads 12 and 13.

The T41's fast-boot SPLs also compare SUBSOCTYPE2's lower half with their
own part's code and print "error ddr_check" for one they do not know: it
reads 0x1111 on a T41ZL and 0x4444 on a T41ZM. A T41ZG's SPL takes 0x3333
or 0x4444; which one a T41ZG carries is not known, and the model leaves 0.
``-global ingenic-t40.efuse-subsoctype2=<word>`` sets the whole word. A T41ZM
image (sc401ai) boots to its login with the default and streams. A T41ZG
image prints "error ddr_check" with the default 0 and boots on regardless;
with 0xcccc3333 and with 0xcccc4444 it prints nothing and boots the same, so
neither value is told from the other here.

Ingenic's T23DL and T41ZM/ZG demo images (ZRT_SOC\_\*) start no application
and carry no streaming server: rcS has the SDK sample commented out, and
what the T23DL images ship in its place is a client of an imp_sync_server
that is in no image. The SDK's own ``sample-Encoder-video`` (built from the
release's userland, on its toolchain, for the tag's size and nrvbs) added to
``/system/bin`` writes the stream to /tmp; with no network device, ``dd`` it
to the recovery partition (mtd4) and read it from the flash file. The
T23DL's SPL probes past its 32 MB of DRAM to size it, where the DDR
window reads 0 as on the part (``-m 32M``). Its 2024 images are
built for a gc2063 (named gc2053), its 2025 ones for a gc2053; the first
nrvbs frames of the main stream are the kernel phase's cache and are drawn
at the start exposure.

The T40's Zeratul (SDK 2023-04-10) has no core in its fast boot: the SPL
reads the tag, sets the start EV from the light sensor (SADC, ``aux0`` and
``aux1``: ``-global ingenic-sadc.aux0=<mV>``) and the tag's AE table into the
same result block, and boots the kernel without U-Boot; the kernel's
built-in ISP driver starts the sensor at that EV. Its libimp runs on a
T40N, XP or A (``-global ingenic-t40.soc-variant=t40n``), not a T40NN, and
checks eFuse word 0x13 against a hash of the chip ID, which the model
answers. An image built from the SDK for a gc2063, with the sample
encoder its fast-boot guide adds, records from its first frames:

.. code-block:: shell

   qemu-system-mipsel -M ingenic-t40 -m 128M -display none \
       -global ingenic-t40.soc-variant=t40n \
       -drive file=zrt-t40n-gc2063.bin,format=raw,if=none \
       -device image-sensor,model=gc2063,bus=i2c1 \
       -serial null -serial stdio
