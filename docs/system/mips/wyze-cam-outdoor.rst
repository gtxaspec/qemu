..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _wyze-cam-outdoor:

Wyze Cam Outdoor
================

The battery cameras of this name, whose MCU is a part of the machine.

Wyze Cam Outdoor v2 MCU
-----------------------

A Zeratul battery camera has a part beside the SoC that powers it, of the
board vendor's choosing (an STM32, an ATBM6441 or ATBM6431, an XR871...).
The Wyze Cam Outdoor v2's is an STM32L0 that runs the SoC's own power,
the Wi-Fi's, the PIR's and a red LED, an RTC with two daily alarms, a
watchdog, and the button, charger and PIR inputs, all read and set over
I2C at 0x11 by Ingenic's ``zrt_cam_daemon`` and the board's ``od_cam``.
``-device wyze-wco2-mcu`` models Wyze's firmware 02.01.09 and answers as it does: only after a rising edge on its
wake pin (SoC GPIO 53) and for the one command that edge starts, with a
CRC-8 after each 8-byte status and data.

On the Wyze Cam Outdoor v2 the MCU is on a bit-banged bus, SDA 54 and SCL
51, next to the fuel gauge's (SDA 57, SCL 58):

.. code-block:: shell

   qemu-bsp.sh -i wco2.bin -V t31zx -m 128M -R \
       -E "-device image-sensor,model=gc2063,bus=i2c0 \
           -device bcm43438,bus=msc1,netdev=w0,reg-on-pin=-1 \
           -netdev user,id=w0 \
           -device ingenic-gpio-i2c,id=i2c-gpio1,sda=57,scl=58 \
           -device cw2015,bus=i2c-gpio1,voltage-mv=3900 \
           -device ingenic-gpio-i2c,id=i2c-gpio2,sda=54,scl=51 \
           -device wyze-wco2-mcu,bus=i2c-gpio2,id=mcu"

.. list-table::
   :header-rows: 1

   * - Property
     - Default
     -
   * - ``wake-pin``
     - 53
     - SoC GPIO the wake edge comes from
   * - ``int-pin``
     - 10
     - SoC GPIO the 10 ms interrupt pulse goes to
   * - ``wifi-pin``
     - -1
     - SoC GPIO for the Wi-Fi power, when no ``bcm43438`` is there
   * - ``version``
     - ``02.01.09``
     - what ``0xc001`` returns, up to 8 characters
   * - ``quit-on-power-off``
     - off
     - quit when the MCU cuts the SoC's power
   * - ``wdt-scale``
     - 1
     - stretches the MCU's watchdog by this factor

The Wi-Fi power is wired to the ``bcm43438``'s ``reg-on`` when there is one.
The outputs read back with ``qom-get`` as ``out-wifi``, ``out-pir``,
``out-red-led``, ``out-int``, ``out-master`` and ``out-charge-led``.

The inputs change at run time with ``qom-set``, and set the event flags the
firmware does: ``button`` (two presses are a second event), ``pir``,
``pir-b``, ``pir-adc`` (the sample, 12 bits, 2048 at start), ``wifi-wake``,
``battery-alert``, ``usb-power``, ``charge-stat`` and ``power-switch`` (on at
start). The RTC starts at the host's time and runs on QEMU's RTC clock,
so ``-rtc clock=vm`` puts it on virtual time.

The SoC's power is the ``out-master`` output. When the MCU drops it, as a
camera going to sleep asks it to, the SoC's CPU stops while the board and
the MCU run on, so a PIR or button event or an alarm wakes it. When the MCU raises it again (that wake, its watchdog when the
SoC stops feeding it, a recovery command), the machine is reset, as from
a cold boot; with ``quit-on-power-off`` the drop quits instead. The stock image's daemons enable the watchdog, so a
guest that stops feeding it reboots.

The watchdog is re-armed each time the SoC gets its power, and the stock
image disables it only once its init scripts run. A host that boots the
SoC slower than the 32 s default period is bitten into a reboot loop, so
give such a host ``wdt-scale=10`` or more.

Sleep and wake
~~~~~~~~~~~~~~

The stock app sleeps by itself when it has no task (``go_sleep_immediately``
on the console): it feeds the watchdog, sets the next alarm (``0x4009``),
turns the Wi-Fi off (``0x4004``) and sends ``poweroff_master`` (``0x0001``).
The MCU drops ``out-master``, which stops the SoC's CPUs. Before that the app
powers the PIR (``0x4006``), but only on a paired camera: one with a
``[WIFI];SSID=...`` token in the boot environment (``senv;...eenv;``) the SPL
hands the kernel. Raise an input to wake it:

.. code-block:: shell

   qom-set /machine/peripheral/mcu button true     # then false
   qom-set /machine/peripheral/mcu pir-adc 3500    # outside the PIR window
   qom-set /machine/peripheral/mcu pir true        # then false

The charger does not wake it: the app disables charge wakeup (``0x401c``)
for its sleep. The machine resets as from a cold boot, and the app prints
the reason it read from the MCU (``wakeupFlag : 0X1`` for the button, ``0X20``
for the PIR). A PIR wake starts the app's alarm recording; the sensor and
ISP models do not yet deliver it frames, so the app gives up and sleeps
again. ``wco2-sleep-e2e.py`` runs the cycle on a stock image, paired in a
copy: boot, sleep, wake by the PIR, sleep, wake by the button, checking
the SoC stopped and cold-booted each time:

.. code-block:: shell

   contrib/ingenic/wco2-sleep-e2e.py wco2.bin --wdt-scale 10

``-trace 'wyze_wco2_mcu*'`` logs each command, output change and NAK.

Wyze Cam Outdoor v1 (WVOD1, a T20Z)
-----------------------------------

The stock flash boots as it is (the SPL runs from the flash image; a T20
bootrom with ``-bios`` and ``-global ingenic-gpio.in-pc=0xfffffffd`` gives the
same boot). Its board is the Outdoor
v2's with an older MCU: the same STM32L0 and the same frames on a
bit-banged bus at address 0x11 (pads 54 and 51), woken by a rising edge
on PC18 (GPIO 82; the v2's is 53), but firmware 01.01.45, whose replies are
8 bytes with no CRC-8, so ``crc=off``. The Wi-Fi is a BCM43438 on MSC1 (the
``cywdhd`` driver and ``fw_bcm43438a1.bin``), its power switched by the MCU and
its out-of-band interrupt on PC17: the driver prints ``host_oob_irq: 156``,
an IRQ number, which is GPIO 81 on a T20 (the first GPIO IRQ is 75). The fuel
gauge is a CW2015 on pads 79 (SDA) and 77 (SCL), the sensor an SC2235 on
pads 12 (SDA) and 13 (SCL), and the card detect is the reference board's
PB27. A card goes in as for any machine; the ssid and psk below are made up
(the camera's own are in the flash's tag partition, where its boot
environment carries them):

.. code-block:: shell

   qemu-system-mipsel -M ingenic-t20 -m 128M -display none \
       -global ingenic-t31.soc-variant=t20z \
       -drive file=wvod1-flash.bin,format=raw,if=none \
       -drive file=card.img,format=raw,if=sd \
       -serial null -serial stdio \
       -device ingenic-gpio-i2c,id=i2c-gpio0,sda=12,scl=13 \
       -device image-sensor,model=sc2235,bus=i2c-gpio0 \
       -device ingenic-gpio-i2c,id=i2c-gpio1,sda=79,scl=77 \
       -device cw2015,id=gauge,bus=i2c-gpio1,voltage-mv=3900 \
       -device ingenic-gpio-i2c,id=i2c-gpio2,sda=54,scl=51 \
       -rtc clock=vm \
       -device wyze-wco2-mcu,id=mcu,bus=i2c-gpio2,wake-pin=82,version=01.01.45,crc=off,rtc-start=946684800 \
       -device bcm43438,bus=msc1,netdev=w0,reg-on-pin=-1,host-wake-pin=81,ssid=<ssid>,psk=<psk> \
       -netdev user,id=w0,net=192.168.200.0/24,host=192.168.200.1

The console is UART1. ``rtc-start`` is where the camera's own clock reads at
power-on (the year 2000): the app sets the MCU's alarms by it, and an MCU on
the host's time would take them for the next midnight. The stock scripts check the MCU's version against the
``mcu.ver`` in its system partition and flash the MCU through its boot loader
when they differ (a reboot loop): ``version=01.01.45`` is what it holds. With
the card in, the app mounts it and writes its event thumbnails. What is
modelled and how to drive it from the monitor:

.. list-table::
   :header-rows: 1

   * - What
     - Pad or part
     - Monitor
   * - button (the app's, the MCU's KEY0)
     - MCU PA15
     - ``qom-set /machine/peripheral/mcu button true``, then ``false``
   * - button (the shell scripts', low = pressed)
     - PC12 (GPIO 76)
     - ``qom-set /machine/soc/gpio in-pc 0xffffefff``
   * - PIR
     - MCU, analog (``pir-adc``, 12 bits) and digital
     - ``qom-set /machine/peripheral/mcu pir-adc 3500``, ``pir true``
   * - battery
     - CW2015
     - ``qom-set /machine/peripheral/gauge voltage-mv 3600``, MCU
       ``battery-alert``, ``usb-power``, ``charge-stat``
   * - light (CdS), the app's day/night
     - SADC channel 0, a low reading is dark
     - ``qom-set /machine/soc/sadc aux0 20``: at or under 26 the app turns
       the IR LED (PB17) on and pulses the IR cut on PC8, from 28 up it
       pulses PC9 and leaves the LED off
   * - status LEDs
     - PB8 blinking, PB9 solid then off during boot
     - ``xp /1xw 0x10010100``, bits 8 and 9
   * - Wi-Fi power, red LED, PIR power
     - MCU outputs
     - ``qom-get /machine/peripheral/mcu out-wifi`` (``out-red-led``,
       ``out-pir``)

The stock app joins its Wi-Fi network with the dongle's own supplicant
(``sup_wpa``, a key in a ``wsec_pmk_t``, then the SSID), which the BCM43438 model
answers: the camera associates, the handshake runs in the model, and the
camera takes its static address. The ``ssid`` and ``psk`` of the device are the
network the camera was paired to, in the boot environment the SPL hands the
kernel (the ``[DUAL]`` section of the tag partition), so a run with a flash
of someone's camera needs those two, which the flash itself holds: read
them from it for your own, never publish them.

Then the camera looks for its base station at 192.168.200.1 and, without
its software, sleeps ("zlink connect timeout") and is woken by the MCU's
alarm in under a minute: a run is a series of short boots.
``contrib/ingenic/wvod1-station/`` runs the station's own programs
beside it, in a namespace with no route out, from the two flash dumps to a
motion clip.
