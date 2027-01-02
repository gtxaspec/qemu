..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _ingenic-board:

Ingenic board devices
=====================

USB, I2C, SPI and audio devices around the SoC.

USB UVC camera
--------------

``usb-uvc-camera`` is a UVC 1.1 webcam for the guest's USB host: the
guest's uvcvideo driver binds to it, ``/dev/video0`` appears and a V4L2
program gets frames. It is built for the A1's three DWC2 hosts (the SDK's
``sample-usbcamera`` wants one) and goes on any DWC2 bus:

.. code-block:: shell

   qemu-system-mipsel -M ingenic-a1 ... \
       -device usb-uvc-camera,bus=usb-bus.1,port=1

The three A1 hosts' buses are ``usb-bus.0``, ``usb-bus.1`` and ``usb-bus.2``,
for OTG0 (0x13600000), OTG1 and OTG2. The guest's kernel needs ``CONFIG_USB_VIDEO_CLASS`` and the V4L2 core: the
SDK's A1 kernel has no media support, so its demo image cannot bind the
camera as shipped.

The descriptors are an interface association with a video control
interface (a camera terminal, a processing unit with brightness and
contrast, a USB output terminal) and a video streaming interface with
three formats: MJPEG at 1920x1080, 1280x720, 640x480, 640x360 and
320x240; YUYV and NV12 at 640x480, 640x360 and 320x240. Every size
runs at 30, 15 or 1 frames a second. The stream is bulk, with 12-byte
payload headers (FID, EOF, PTS and SCR) and 16 KiB payloads
(``payload=``); a payload that ends on a packet boundary is followed by a
zero-length packet. Isochronous streaming is not modelled, and neither
is H.264: the sample's ``1`` type (H.264) finds no such format.

The pictures are a colour-bar pattern that scrolls, with a square that
bounces; the frame number is stamped in the top left corner, as 16
binary cells (the most significant first, white for a 1) over six
decimal digits, so a test sees whether the picture moves. ``stamp=off``
leaves it out. ``sensor=ID`` takes the scene of an ``image-sensor`` device
instead, its light, its video file and its noise included. The
brightness and contrast controls act on the luma. MJPEG is encoded by
the model itself (baseline, ``quality=`` 1 to 100, 85 by default), one
picture when the guest asks for it, so a 1080p stream costs the host
about 40 ms a picture. It is 4:2:2, as webcams send it, because that is
what the A1's JPEG block decodes into YUYV (a 4:2:0 file, which
``mjpeg-422=off`` gives, comes out of it with its chroma scrambled).

Board I2C devices
-----------------

Some boards put an I2C bus on plain GPIOs, not on a controller's pads, as
the kernel's ``i2c-gpio`` does. ``ingenic-gpio-i2c`` is that bus, on any
Ingenic machine; the guest bit-bangs it through the GPIO registers.

================ ==========================================================
Property         Meaning
================ ==========================================================
``sda``, ``scl`` the two GPIO numbers (port \* 32 + pad: PB25 is 57)
``gpio``         the GPIO controller, when there is more than one (rare)
``id``           the bus's name for ``bus=``; ``gpio-i2c<sda>`` without one
================ ==========================================================

Any number can coexist, each on its own two pads. A Wyze Cam Outdoor v2
(T31ZX) has a CellWise CW2015 battery gauge on PB25 and PB26 (the kernel's
``/dev/i2c-1``, ``1-0062``) and its board MCU on PB22 and PB19 (``/dev/i2c-2``):

.. code-block:: shell

   -device ingenic-gpio-i2c,id=i2c-gpio1,sda=57,scl=58 \
   -device cw2015,id=gauge,bus=i2c-gpio1,voltage-mv=3900

``cw2015`` is the gauge, at 0x62 unless given an ``address``. It follows the
CW2015-DS V2.1 datasheet: it powers up asleep (MODE 0xc0), a write of 0 to
MODE wakes it, VCELL and SOC arrive 10 ms later and every 250 ms after,
and a quick start or a POR in MODE restarts them (a POR also puts it back
to sleep). The 64-byte profile at 0x10 and UFG in CONFIG are kept through
a POR, as the part keeps them in flash. ALRT in RRT_ALRT sets when SOC
falls to ATHD or below and only the host clears it; the ``alrt`` output is
its pin, low while it is set. The battery is set with ``qom-set`` while the
guest runs:

.. list-table::
   :header-rows: 1

   * - Property
     - Meaning
   * - ``voltage-mv``
     - the cell voltage (default 4000); under 2500 the part sleeps
   * - ``soc``
     - the charge in percent; -1 (default), the part estimates it from the
       voltage
   * - ``rrt``
     - the remaining run time in minutes (default 0)

.. code-block:: shell

   qom-set /machine/peripheral/gauge voltage-mv 3600

EEPROM and external RTC
-----------------------

Vendor SDKs test two parts that a camera board may carry on an I2C bus; the
models are off until a ``-device`` adds them (``-E`` for ``qemu-bsp.sh``).

``at24c-eeprom`` is the AT24C series. The SDKs' ``sample_eeprom`` binds a 24C16
at I2C adapter 1, address 0x50:

.. code-block:: shell

   -device at24c-eeprom,bus=i2c1,address=0x50,rom-size=2048

A 24C04, 24C08 or 24C16 (``rom-size`` 512, 1024, 2048) has a one-byte word
address and takes the bits above it from the I2C address, so it answers on
2, 4 or 8 addresses from ``address`` up (0x50 to 0x57 for a 24C16, whose
``address`` must be a multiple of that count); 256 bytes or fewer is one
address, 4096 and more a two-byte word address. ``page-size=16`` makes a
write wrap inside its page as the part does (default 0: no page edge).
``drive=`` keeps the contents in a file of ``rom-size`` bytes; ``writable=off``
write-protects it. Writes take no time.

``pcf8563`` is the NXP PCF8563 RTC (the HYM8563 has the same registers), at
0x51 unless given an ``address``, for the Linux ``rtc-pcf8563`` driver and the
SDK's ``sample-alarm`` on a board without the SoC's own RTC:

.. code-block:: shell

   -device pcf8563,bus=i2c1,int-pin=40

.. list-table::
   :header-rows: 1

   * - Property
     - Meaning
   * - ``vl``
     - start with the VL flag set, as a part first powered (default off: the
       clock is valid and is the host's)
   * - ``int-pin``
     - the SoC GPIO the INT pin goes to (port \* 32 + pad; default -1, none);
       INT is open-drain, low while active
   * - ``gpio``
     - the GPIO controller, when there is more than one

The time is the host clock (``-rtc base=...,clock=vm`` moves it) plus the
offset a write of the time sets. The registers keep their values over a
machine reset, as the part is not reset by the SoC. The alarm (minute,
hour, day, weekday) sets AF when the minute increments to a match, as the
data sheet says, so an alarm set for the minute that is running waits for
its next turn; the part has no seconds alarm. The countdown timer runs its
four clocks, TF and INT as a level or a pulse (TI_TP). Not modelled: CLKOUT
(its bits read back), the EXT_CLK test mode and POR override.

Camera board pin wiring is up to the kernel's device tree or board file
(the IRQ for ``rtc-pcf8563`` is the pad ``int-pin`` names).

SPI slave
---------

The T31, T32 and T33 can be an SPI slave too (SSI_SLV), each with a port
that puts its pins on a chip select of the SoC's own SPI master, as the SDK's
loop test wires a board: ``ingenic-ssi-slv-port`` on the T31 and
``ingenic-sslv-port`` on the T32 and T33, whose slave is another block.

.. code-block:: shell

   -device ingenic-sslv-port,bus=ssi0,cs=1

The SDK's ``sample_ssi`` (T32, T33) is a driver for the slave, ``spi_slv.ko``, a
program that reads it and ``spidev_test`` for the master. The driver asks for a
clock ``gate_ssi_slv``, which the 4.4 kernels call ``gate_slv``: the slave's
device tree node needs ``clocks = <&clock CLK_GATE_SLV>`` with that name. Its
program uses the DMA calls, which the driver as shipped is built without.

.. _ingenic-board-audio:

Audio
-----

Every T-series SoC's audio controller (AIC) and internal codec are
emulated, as are the A1's AIC0 and codec, and the digital microphone (DMIC)
of the T30, T31, T32, T32 Pro, T40 and T41 (the T33 has none), so the SDK's ``audio.ko`` and
``libimp`` record and play at the rate the driver sets: the codec's rate on
the T series, 1/256 of the CPM's I2S0 clocks on the A1, whose AIC is the
I2S master. The A1's AIC1 feeds HDMI (``hdmi_audio.ko`` enables it with no
codec on its pins) at the CPM's I2S1 clock over 64 times I2SDIV's DV, which
is 4 at reset: its frames go to the
HDMI transmitter's audio sink, which counts them while the transmitter's
audio path is enabled (HDMI mode, locked PHY, audio clock on, an I2S input
enabled in AUD_CONF0) and plays nothing. The counts are QOM properties of
``/machine/soc/hdmi`` (``audio-frames``, ``-dropped``, ``-nonzero``, ``-active``,
``-peak``, ``-crossings``, ``-rate``; ``qom-get`` from the monitor), so a test can
tell that a tone arrived and at what pitch. The speaker goes to an audiodev,
for instance a WAV file. The
TX FIFO level in AICSR follows the frames played, not the last threshold
crossing.
A microphone hears the audiodev's input unless its device's ``mic`` sets a
test tone (``tone[:<Hz>[:<dBFS>]]``, 1 kHz at -20 dBFS by default) or a
16-bit PCM WAV file to loop: ``ingenic-aic`` for the codec, ``ingenic-dmic``
for the T30, T31 and T40 DMIC, ``ingenic-as-dmic`` for the T32, T32 Pro and
T41 one.

.. code-block:: shell

   qemu-system-mipsel -M ingenic-t31 ... \
       -audiodev wav,id=snd0,path=speaker.wav -machine audiodev=snd0 \
       -global ingenic-aic.mic=tone:1000 -global ingenic-dmic.mic=tone:700

Gains, mutes and filters are registers only; vendor ``libimp`` adds its own
software gain, 10 dB at raptor's default volume. The 4.4 kernels'
``audio.ko`` drives the DMIC only when loaded with ``dmic_enable=1``; the 3.10
ones need ``CONFIG_JZ_TS_DMIC`` (thingino's ``BR2_THINGINO_AUDIO_DMIC``).
