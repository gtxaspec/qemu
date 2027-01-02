..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _ingenic:

Ingenic XBurst boards (``ingenic-t10``, ``ingenic-t20``, ``ingenic-t21``, ``ingenic-t23``, ``ingenic-t30``, ``ingenic-t31``, ``ingenic-t32``, ``ingenic-t33``, ``ingenic-t40``, ``ingenic-t41``, ``ingenic-a1``)
================================================================================================================================================================================================================

Eight XBurst1 single-core MIPS32r2 SoCs (T10, T20, T21, T23, T30, T31,
T32, T33) and three XBurst2 dual-core SMP SoCs (A1, T40, T41) used in
IP cameras, embedded recorders and IoT devices.

QEMU machine names match the part numbers: ``ingenic-t10`` through
``ingenic-t33``, plus ``ingenic-a1``, ``ingenic-t40`` and
``ingenic-t41``. Each XBurst1 machine has subvariants selectable via
``-global ingenic-t31.soc-variant=<name>`` (for example, ``t31x``,
``t32nq``, ``t20l``); subvariant controls cpuid, DDR geometry and the
clocking configuration. The C100 runs as a T31 variant (``c100``), the
T32Pro and CW080 as T32 variants (``t32prozn``, ``cw080sn`` and others).
The CW080 is a T32Pro die with the T33's ISP firmware and no Ethernet pins;
its block stays in the model, as its SDK's device tree leaves it disabled.
Its own image sensors, ``gc8613a``, ``gc13b0``, ``imx681`` and ``sc431hai``,
are ``image-sensor`` models like the others: the IDs, addresses and mode
timing of the SDK 2.1.0 drivers.
``-m`` is the board's DDR: at most 256 MiB on an XBurst1 SoC, below its
peripherals; on the T40, T41 and A1 (up to 512 MiB, 512 MiB and 1 GiB)
all of it shows again from 0x20000000. QEMU warns when ``-m`` is less
than the subvariant has.

Supported peripherals:

-  CPM (clock and PLL control), DDR2/DDR3 controller with InnoSilicon
   PHY
-  SPI-NOR flash controller (V1 on T10-T31, V2 on T32/T33/XBurst2),
   its part 8 (for an image of exactly 8 MiB), 16, 32 or 64 MiB to fit the
   image (``jedec-id`` sets its ID)
-  Ethernet: vendor MAC (older dwmac) on T-series and T40/T41,
   dwxgmac2 on A1
-  DWC2 USB host (3 controllers on A1, one on T40/T41 and the
   T-series)
-  TCU + OST register page: 8 timer/PWM channels, watchdog (channel
   16) and the embedded 64-bit OST counter
-  Dedicated PWM controller (V2) at 0x13450000 on T32/T33 and at
   0x13460000 on A1/T40/T41
-  Real-time clock, true random number generator, I2C, SDHCI/MSC,
   PDMA, GPIO, SADC, INTC and UART
-  I2C0 bit-banged through its pads as GPIOs on the T-series, T40 and
   T41, as vendor factory probes and the T10's kernels do
-  SDIO cards on the MSC and SDHCI controllers, whose buses are named
   ``msc0`` and ``msc1`` on the T-series, T40 and T41
-  Wi-Fi as the cameras' Linux drivers see it: AICSemi AIC8800,
   AIC8800D80, AIC8800DC and AIC8800DW on USB and AIC8800D80 on SDIO,
   AltoBeam ATBM60xx on SDIO or USB, Wi-Fi 6 parts included, Broadcom
   BCM43438 and BCM43436 on SDIO, HiSilicon Hi3881 on SDIO and WS73V100
   on USB, Huge-IC TXW901U on USB, iComm-semi SSV6155P and SSV6355 on
   USB and SSV6158 on SDIO, MediaTek MT7601U and Ralink RT5370 on USB, Realtek RTL8189FS,
   RTL8189ES and RTL8192FS on SDIO and RTL8188FU, RTL8188EUS and
   RTL8733BU on USB, Seekwave SWT6621S, WuQi WQ9001 and ZTop ZT9101 on USB,
   with a WPA2 access point to join
   (``-device atbm6031,bus=msc1,netdev=...``) and a client for the
   chip's own access point (``client-netdev=...``)
-  SPI NAND on the flash controller, and the LZMA engines of the T23,
   T32, T33, T40 and T41
-  AES, DES, HASH and RSA engines; the RSA engine needs GMP to build
-  Camera video on every T-series SoC and the T40 and T41: image
   sensors on I2C (``-device image-sensor``), every model thingino's
   cameras and the vendor SDK demos use, the ISP with its OSD, the IPU,
   the IVDC line ring and the H.264, H.265 and JPEG encoders
-  Audio: the AIC with the internal codec, and the DMIC of the T30,
   T31, T32, T33, T40 and T41
-  AHCI SATA (A1 only)
-  Per-core INTC, Core OST and CCU on the XBurst2 family

Blocks without a model, such as the T40's LDC and the display
outputs, are unimplemented stubs. The Ethernet MAC takes the netdev
named ``n0``. The pages below cover each part in detail. The
launch and trace scripts are in ``contrib/ingenic/``, which has a README of
its own.

.. toctree::
   :maxdepth: 1

   ingenic-boot
   ingenic-fast-boot
   ingenic-sd
   ingenic-ethernet
   ingenic-wifi
   ingenic-atbm6441
   ingenic-video
   ingenic-motors
   ingenic-board
   ingenic-cpu
   ingenic-a1
   wyze-cam-outdoor

:ref:`ingenic-testing` has how to build and test them, and
:ref:`their build for WebAssembly <ingenic-building-for-webassembly>`, which
runs under Node.js or in a browser.

.. _ingenic-variants:

Supported variants
------------------

.. list-table::
   :header-rows: 1

   * - Family
     - Variants
   * - T10
     - t10, t10l, t10n, t10a
   * - T20
     - t20n, t20x, t20l, t20z
   * - T21
     - t21n, t21l, t21z
   * - T23
     - t23n, t23x, t23dl, t23zn
   * - T30
     - t30n, t30x, t30l, t30a, t30z
   * - T31
     - t31n, t31x, t31l, t31a, t31zl, t31zx, t31al, t31zc, t31lc
   * - C100
     - c100 (a T31 machine)
   * - T32
     - t32nq, t32lq, t32xq, t32zn
   * - T32Pro
     - t32prozl, t32prozn, t32prozx, t32provl, t32provn, t32provx, t32provnp,
       t32proa (a T32 machine)
   * - CW080
     - cw080sn, cw080snp (a T32 machine)
   * - T33
     - t33n, t33zl, t33zn
   * - T40
     - t40n, t40nn, t40xp, t40a
   * - T41
     - t41nq, t41lq, t41zn, t41xq, t41zx
   * - A1
     - a1n, a1l, a1x, a1a, a1nt

A name that is not in the tables is an error that lists the ones that are
(the empty name is the machine's default).
The variant selects EFUSE/PRid bits and PLL config, read by the
firmware's ``soc`` tool and libimp, and how much DDR the part has: QEMU
warns when ``-m`` gives less, as firmware built for the part stops early
without it. Without ``-m`` each machine has its default RAM, and
``ingenic-t20`` and ``ingenic-t30`` are a t20x and a t30x. The first 256 MiB
of RAM sit below the peripherals, all an XBurst1 SoC takes; on the T40,
T41 and A1 all of it shows again from 0x20000000, where Linux on a
512 MiB T40A or A1X finds the rest (at most 512 MiB on a T40 or T41,
1 GiB on an A1). Above the RAM, up to those 256 MiB, the DDR controller
reads 0 and drops writes, with no bus error and no mirror of the RAM, as
a T23DL (32 MB), T31X and T40N do: a vendor SPL that probes past the RAM
to size it carries on. The XBurst1 parts show their RAM again at
0x20000000 too, with the same hole above it (measured on a T20X, T21N,
T23N, T30X, T31X and T32LQ): a 3.10 kernel's ``dma_common_mmap()`` hands
user space that alias of a KSEG1 buffer. A T32 shows it at 0x30000000,
0x40000000 and 0x80000000 as well.

Every machine reports the model's own chip ID in eFuse words 0 to 2
unless ``efuse-chipid`` gives one, as 24 hex digits (words 0 to 2):
``-global ingenic-t31.efuse-chipid=51454d550badcafe12345678`` on the T10 to
T33, ``ingenic-t40.`` on the T40 and T41, ``ingenic-a1.`` on the A1, so that
several machines in one test are told apart. The words Ingenic computes
from the chip ID follow it: the MXU licence in word 15 of a T20, T21, T30
or T31, and the words the fast-boot SDKs check (see
:ref:`Zeratul fast boot <ingenic-fast-boot>`). ``efuse-file=<path>`` loads a
chip's whole array instead, from a dump of its words (little-endian, from
word 0), in place of every word the model gives. The T21, T23 and T31
windows show 32 words (0x200-0x27f; the key hash is words 16 to 23) and
then read word 4 in every word up to 0x2ff, as a locked T31 and a T21N, T23N
and T23DL do (the T30's window is modelled to word 23 only: none has been
read further).

Booting
-------

Example - boot a flash image::

   qemu-system-mipsel -M ingenic-t31 -m 256M -display none \
       -serial null -serial stdio \
       -drive file=<flash_image>.bin,format=raw,if=none,id=flash0

A uImage given with ``-kernel`` boots directly, unpacked first when it is
gzip or LZMA compressed as thingino's kernels are, and handed over as
thingino's U-Boot hands it: without ``-append``, the command line is the
one the flash image's U-Boot environment builds, or else thingino's default
for the part and RAM size (``mem=``, ``rmem=`` and the console). An
``-initrd`` goes at the top of the kernel's memory, with ``rd_start=``
and ``rd_size=`` added to the command line::

   qemu-system-mipsel -M ingenic-t31 -m 128M -display none \
       -serial null -serial stdio -kernel uImage -initrd rootfs.cpio

When the command line (``-append``, or the default one) already carries
``rd_start=<addr>``, as a kit loaded over DFU does, the initrd is loaded at
that address instead and no second ``rd_start`` is added, so the same
bootargs work under QEMU and after a DFU load. The address must be what the
kernel accepts: a page aligned KSEG0 or KSEG1 address such as
``0x81800000``. A missing ``rd_size=`` is added with the file's size; a
``rd_size=`` that differs from the file's size is kept, as the kernel uses
it, and a warning is printed. QEMU exits with an error, and never moves the
initrd, when ``rd_start`` is not such an address, is outside the RAM, when
the initrd (or ``rd_size``) would end past the ``mem=`` size at 0, or when
it overlaps the loaded kernel image.

The UARTs send and receive at the line rate the guest programs. With
``-global ingenic-uart.line-rate=off``, bytes move at once.

Example - a T31 camera with its GC2053 sensor, its RTSP port forwarded
to the host::

   qemu-system-mipsel -M ingenic-t31 -m 128M -display none \
       -serial null -serial stdio \
       -drive file=<flash_image>.bin,format=raw,if=none,id=flash0 \
       -netdev user,id=n0,hostfwd=tcp::8554-:554 \
       -device image-sensor,model=gc2053,bus=i2c0
