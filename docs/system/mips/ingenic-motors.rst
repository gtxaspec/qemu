..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _ingenic-motors:

Ingenic motors
==============

The SDK's pan and tilt samples drive three kinds of hardware; each has a
device, so the samples' drivers load, move something and stop at a limit.

**Stepper coils on GPIO pads** (``sample_motor``, ``sample_motor2`` of every
part). ``gpio-stepper`` watches four pads, the four coils of a unipolar
motor in the order its half-step table (1000, 1100, 0100, 0110, 0010, 0011,
0001, 1001) energises them, and moves the rotor one step each time the
table index goes up or down (two for a full step). With two pads it is a
quadrature pair. It samples the pads ``settle-us`` after the last change, as
a driver sets its four pins one at a time.

.. list-table::
   :header-rows: 1

   * - Property
     - Meaning
   * - ``phase0`` to ``phase3``
     - the GPIO numbers (port \* 32 + pad: PB22 is 54); ``phase2`` and
       ``phase3`` left out make two
   * - ``range``, ``start``
     - the rotor runs 0 to ``range`` (0: no stop) from ``start``; a step into
       a stop is lost and counted in ``stalls``
   * - ``min-pin``, ``max-pin``
     - limit switches on pads of the same controller, closed (level
       ``limit-level``, 0) within ``limit-margin`` steps of an end
   * - ``position``
     - read (and ``qom-set``, to place the rotor) the position in half steps;
       ``moved``, ``stalls`` and ``glitches`` count
   * - ``lens``, ``lens-axis``, ``lens-step``
     - the position in steps of ``lens-step`` is the ``focus`` or the
       ``zoom`` (``lens-axis``) of the image sensor named by ``lens``, as for
       the ``ms419xx``

A pad takes one device, so each motor has pads of its own. The position
is traced as ``gpio_stepper_move`` (``-trace 'gpio_stepper_*'``). The sample
drivers' pins:

.. list-table::
   :header-rows: 1

   * - Part
     - Sample
     - Horizontal coils, in table order
     - Vertical coils
     - Switches
   * - T10 to T40
     - ``sample_motor``
     - PB22 PB21 PB20 PB19
     - PC11 PC12 PC15 PC16
     - none (the driver counts steps)
   * - T10 to T40
     - ``sample_motor2``
     - same
     - same
     - PC13 PC14 horizontal, PC18 PB28 vertical, active low
   * - T32
     - ``sample_motor2``
     - PC3 PC2 PC1 PC0
     - PC7 PC6 PC5 PC4
     - PC8 PC9, PC10 PC11
   * - T41
     - ``sample_motor2``
     - PD3 PD2 PD1 PD0
     - PD7 PD6 PD5 PD4
     - PD8 PD9, PD10 PD11
   * - T41
     - ``sample_motor``
     - PD12 PD11 PD10 PD9
     - PD16 PD15 PD14 PD13
     - none

(The T32 and T41 drivers put their table's bit 0 on the first pin where
the others put bit 3, so their coils are given last to first.)

The T40's ``sample_motor2`` as the SDK ships it gets no interrupt from PC13,
PC14 and PC18: after it has requested them it asks for their pull-ups with
``jzgpio_set_func(GPIO_PORT_C, GPIO_PULL_UP, ...)``, which that kernel does
not know as a pull and answers by clearing the pads' PxINT. With those
bits set again (``devmem 0x10012014 32 0x46000``) all four switches
interrupt and the sample calibrates and stops at both ends.

.. code-block:: shell

   -device gpio-stepper,id=h,phase0=54,phase1=53,phase2=52,phase3=51,range=4300 \
   -device gpio-stepper,id=v,phase0=75,phase1=76,phase2=79,phase3=80,range=300

**SPI drivers.** ``ms419xx`` (``sample_motor3``, T21 to T41) follows RuiMeng's
MS41929 datasheet (V1.2): 24-bit frames LSB first with chip select high,
registers 0x0b, 0x20 to 0x2a and 0x2c with the datasheet's initial values
and kept bits, and two micro-stepping motors. Each active edge of its
``vd-pin`` (the driver's VDFZ: PB31, PC20 on the T21 and T30, PB25 on the
T23; the rising edge unless MODESEL_FZ is set) starts a move after the DT1
and DT2 waits: PSUM \* 8 256ths of a sine cycle (a full step is 64, what
the vendor driver counts as one) at 3 \* INTCT / ``oscin`` each, whatever the
division, and what is left when the next edge comes is cancelled. The
``position-ab`` and ``position-cd`` properties count forward (CCWCW 0) up, and
the vendor driver's right or up is reverse, so its coordinate is ``range``
less the model's. ``reset-pin`` (PA17; PB26 on the T23) gives the initial values
back while at ``reset-level`` (high: the datasheet's RSTB is active low, but
the driver pulses it high and leaves it low). ``range`` is the stop. ``tmi8152``
(``sample_motor4``) and ``tmi8160`` (``sample_motor5``, the T41's TMI8153 under its
older name, also ``tmi8153``) are two-channel micro-stepping drivers with
8-bit registers, a revolution counter and a count to run to (``step-us`` a
step), and an IR-cut bridge (``ircut``). ``tmi8160`` follows the TMI8160
datasheet (V1.2): its register list with the ID 0x8160, the defaults, the
reserved addresses and the continuous bytes; the datasheet has no bit
fields, so the bits are the SDK driver's. The TMI8152 follows the
TMI8150B datasheet (V0.3) where it has text (CS active low, the IR-cut
table, 64 to 512 micro steps), a reverse engineered driver's behaviour
(github.com/sstepansky/tmi8152-spi-dev: ID 0x8150, a signed 13-bit counter,
low-power bit) and the SDK driver for the rest. The SDK samples put ``ms419xx`` on SSI0 and,
on the T41, the other two on SSI1; the T32's samples put all three on SSI0:

.. code-block:: shell

   -device ms419xx,bus=ssi0,cs=0,vd-pin=63,reset-pin=17,id=ms,range=61888
   -device tmi8160,bus=ssi1,cs=0,id=tmi
   qom-get /machine/peripheral/ms position-ab
   qom-get /machine/peripheral/tmi position-1

The SDK drivers add their own device on chip select 0, so the guest's
device tree must leave it free: a ``spidev`` child there takes the chip
select first (thingino's ``qemu_t32nq`` and ``qemu_t41nq`` images leave it
free).

``ms419xx`` takes a ``variant``: ``ms41929`` (the default) is the two-motor part
above; ``ms41939`` follows RuiMeng's MS41939 sheet (V2.7, 2024.07.04): one
stepper, the beta motor (C and D, registers 0x27 to 0x2a), the 0x0b, 0x20,
0x21 and 0x2c of the larger part, and no 0x22 to 0x25 (a write is dropped
and a read gives 0, motor AB never moves). The IR-cut bridge is register
0x2c as written (``ircut``). The MS41908 of Panasonic's AN41908A (what the
Vanhua Z55D's lens driver is named after) has no sheet in the tree: the
part on that board is an MS41929, and the driver's writes that the
MS41929 sheet lacks (the iris registers from 0x00, written only when the
lens table has an iris) are dropped.

.. list-table::
   :header-rows: 1

   * - Property
     - Meaning
   * - ``range-ab``, ``range-cd``
     - a stop of one motor, in 256ths of a cycle (-1: ``range``)
   * - ``pi-ab-pin``, ``pi-cd-pin``
     - a home sensor on this pad of the SoC's GPIO controller
   * - ``pi-ab-pos``, ``pi-cd-pos``, ``pi-ab-level``, ``pi-cd-level``
     - the pad reads ``pi-*-level`` while the motor is below ``pi-*-pos``,
       the other level from there up
   * - ``pi-led``
     - the sensor reads its upper level while D11 (LEDB, the photo
       interrupter's LED) of the motor's drive register is clear: assumed,
       the sheets give the bit its name only
   * - ``steps-ab``, ``steps-cd``
     - the positions in PSUM units (8 of the 256ths)
   * - ``position-ab``, ``position-cd``
     - read, and ``qom-set`` to put a lens away from its stop
   * - ``out-lead``
     - a read's first data byte is the low byte of the register already for
       the command byte's exchange, for ``ingenic-gpio-spi``

``ingenic-gpio-spi`` is a bit-banged SPI bus on pads of the GPIO controller,
the counterpart of ``ingenic-gpio-i2c``, for a driver that wiggles plain GPIOs:

.. list-table::
   :header-rows: 1

   * - Property
     - Meaning
   * - ``clk``, ``mosi``
     - the GPIO numbers
   * - ``miso``, ``cs``
     - the same, or left out; MISO is driven only while the chip is selected
   * - ``mode``
     - SPI mode 0 to 3 (CPOL << 1 \| CPHA), 0 by default
   * - ``cs-high``
     - chip select is active high (default low)
   * - ``cs-invert``
     - the devices get the opposite of the pad's level
   * - ``lsb-first``
     - bytes are assembled LSB first (default MSB first)
   * - ``id``
     - the bus's name for ``bus=``; ``gpio-spi<clk>`` without one

A byte is exchanged when its eighth bit is in and the reply is shifted out
from the next bit, one on each sampling edge. For the lens drivers' chips,
which put D0 on SOUT while the last command bit is clocked, that is right
with ``out-lead=on``.

A Vanhua Z55D (T31X, GC4653, a zoom lens on an MS41929; the stock firmware's
``ants_spi_ms41908`` takes its pads as ``PIN_* = pad * 100``: CLK PB29, MOSI
PB27, MISO PB28, CS PB30, VD_FZ PB31, zoom PI PB22, focus PI PB19). Zoom is
motor AB (register 0x24) and focus motor CD (0x29): the stock driver finds
each home sensor, with the flag at 219 steps for the zoom and 309 for the
focus (a step is 64 units; the stops 401 and 1201 steps are taken from the
lens table, the sensors' places are assumed). Two pads of the SoC read as
pressed buttons unless held low: PA9, PA14 and PA16 here (``in-pa``), or the
app's factory reset key goes off every 5 seconds.

.. code-block:: shell

   -device image-sensor,model=gc4653,bus=i2c0 \
   -device ingenic-gpio-spi,id=lens-spi,clk=61,mosi=59,miso=60,cs=62,cs-high=on,mode=3 \
   -device ms419xx,id=lens,bus=lens-spi,cs=0,vd-pin=63,out-lead=on,range-ab=25664,range-cd=76864,pi-ab-pin=54,pi-ab-pos=14016,pi-ab-level=1,pi-cd-pin=51,pi-cd-pos=19776,pi-cd-level=1 \
   -global ingenic-gpio.in-pa=0xfffebdff
   qom-get /machine/peripheral/lens steps-ab

An EZVIZ CS-MY3-3WHY (a T31 with a JXQ03P, a PCF85163 clock, a 10/100 Ethernet
PHY and an RTL8188FTV on USB) pans through an MS41939 and tilts through four
pads. Its stock SPL powers the board off (an RTC hibernate) unless eFuse word
13 is not zero, which a T31X reads and a T31ZX does: boot it as a
``t31zx``. The kernel registers SSI channel 1 only: the ``ez_ms419x9`` driver
bit-bangs the chip select on PB30 and sets the chip up with the table it
shares with the larger parts (0x22 to 0x25 are written, and dropped by an
MS41939), drives motor CD only and reads the IR-cut bridge (0x2c) back, so
the device sits on a ``cs`` no SSI controller wires and takes PB30 as its
``cs-pin``. The pan is 179 units a degree, the tilt 11.3 half steps. The
clock is a PCF8563 at 0x51 on the kernel's i2c-gpio bus (PB25 and PB26);
the NXP PCF85163 is taken for the same registers, which is assumed (the
only public description found repeats the PCF8563's). The kernel talks to
its PHY as an RTL8201F when ``phy-id`` says so (it pages register 17 then, as
the board's driver does; with the model's 0x00000128 it takes another path).
The wire gets an address by DHCP from the user-mode network, so the net is
the app's own 192.0.0.0/24.

.. code-block:: shell

   -M ingenic-t31 -m 128M -global ingenic-t31.soc-variant=t31zx \
   -netdev user,id=n0,net=192.0.0.0/24,host=192.0.0.2,restrict=on \
   -global ingenic-gmac.phy-id=0x001cc816 \
   -device image-sensor,model=jxq03p,bus=i2c0 \
   -device ingenic-gpio-i2c,id=i2c-gpio1,sda=57,scl=58 -device pcf8563,bus=i2c-gpio1 \
   -device ms419xx,id=pan,bus=ssi1,cs=2,cs-pin=62,variant=ms41939,vd-pin=49,reset-pin=50,range-cd=32000 \
   -device gpio-stepper,id=tilt,phase0=51,phase1=54,phase2=52,phase3=53,range=900 \
   -netdev user,id=w0,restrict=on -device rtl8188fu,bus=usb-bus.0,port=1,netdev=w0,ssid=lab,psk=passphrase1

The app's start-up self test drives the pan to its stop and across, and
the tilt up and back; ``t_tool 2562 MOTOR <0 pan, 1 tilt> <angle> <0|1> <speed 1..3>``
from a shell moves them, ``t_tool 2562 RTC 0`` reads the clock the app
takes its time from.

A 360 AP6PCM03 (a T31X, a GC4653, an ATBM6031 on ``msc1``, Ethernet, a pan and
tilt of two steppers) boots its stock firmware to the app with:

.. code-block:: shell

   -M ingenic-t31 -m 128M -global ingenic-t31.soc-variant=t31x \
   -device image-sensor,id=cam,model=gc4653,bus=i2c0,ircut=59,,60,irled=14 \
   -netdev user,id=n0,restrict=on -netdev user,id=w0,restrict=on \
   -device atbm6031,bus=msc1,netdev=w0,ssid=lab,psk=passphrase1,legacy-config=on \
   -device gpio-stepper,id=ptz,phase0=49,phase1=50,phase2=57,phase3=58

Three things keep the app from its video without them. Its sinfo module
finds the sensor (at 0x29, after a miss at 0x30) only when the model is on
``bus=i2c0``; without it the encoder channels fail to add and the app loops
on setting the IR cut. The app reads wlan0's MAC for its SDK: with no Wi-Fi
chip that string is empty, the SDK refuses it (``sdk init failed. ec=-1006``),
the app exits and its watchdog starts it again every 31 s. And the chip's
2021 driver (SVN 1997) takes the low 16 bits of the startup indication's
config word as the station count and stops on more than 14, which the
default word (0x0808) is: ``legacy-config=on`` gives it 8. With the
three, the app starts three encoder channels (2560x1440, 640x360 and a
2304x1296 JPEG) and waits for a phone to scan its QR code
(``recv bind request qrcode info``); the cloud is out of reach. A flash whose
``mtd`` partition was erased boots the app's first-run files again and probes
the sensor right after ``modprobe sinfo``, which can come before mdev has made
``/dev/sinfo``: ``sample_sinfo /system_rw/sensor_name`` by hand then settles it.

The IR cut is two pads of a bridge, the IR LED a third: PB27 (59) pulsed high
300 ms puts the filter in (day), PB28 (60) pulsed 300 ms takes it out
(night), and PA14 (14) goes low 100 ms after the day pulse and high 100 ms
after the night one. All three are low otherwise; the app sets them low
when it starts and pulses 59 twice, 2.4 s apart. ``ircut=59,,60`` and
``irled=14`` on the sensor follow them. Day and night are the app's own
(``software_ir_process`` of its video library, once a second) from the ISP's
EV and white balance gains, not the SADC: night is an EV of 684801 or more,
or 235500 with a blue gain under 123, three checks in a row. The model's EV
with the bars is 1414 at ``light`` 100, 5746 at 20, 20101 at 5, 94102 at 1
and 370623 at 0, so the bars never get there; a dark ``scene=`` (flat Y 10,
U 200, V 110) gives 726344 and then night, a bright one (Y 235) 281 and
day. The LED lights the scene in the model, so a dark scene drops out of
night now and then and comes back.

The pan and tilt share four pads, PB17 PB18 PB25 PB26 (49, 50, 57, 58) in
the half-step table's order, and PB30 (62) picks the axis: low for the pan,
high for the tilt. The app homes both some 10 s after it starts, the pan
first (about 3000 pad changes), then the tilt (700). One ``gpio-stepper``
sees the two axes as one rotor.

**I2C driver.** ``ms32006`` (``sample_motor_i2c``, T23 and T32) is a two-channel
stepper driver at 0x10 on the sample's bus, ``/dev/i2c-1`` on the T23 and
``/dev/i2c-2`` on the T32: ``-device ms32006,bus=i2c1,id=mot`` (``bus=i2c2`` on
the T32) (wired as the T23 PIKE board's: SDATA and SCLK on the SoC's I2C, a 24 MHz clock on PB27's PWM2). Its ``position-a`` and ``position-b`` follow the steps
started through registers 0x01 to 0x09.

The ``motor-iic`` device (also at 0x10 by default, ``-device motor-iic,bus=i2c2,id=mot``)
is the chip behind a Veepai T23N PTZ firmware's ``motor_iic.ko``: its registers
are not the MS32006's (the same addresses mean other things), two banks with a
word port that takes a ramp and a step count, and a position counter the module
polls; ``position-x`` and ``position-y`` follow it. Its source header lists each
register with the function that uses it.

The MS32006's registers and the TMI8152's map are taken from the drivers
that use them (no datasheet is in the archive), as each device's
source header says; no TMI8152C I2C sample is in the T32/T33 SDK, so there
is no TMI8152C model.
