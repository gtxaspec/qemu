..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _atbm-own-firmware:

ATBM6441 with its own firmware
==============================

``-device atbm6441`` models the chip's behaviour from the host's side. To
run the chip's own firmware instead, start it in ``qemu-system-nds32``
(machine ``atbm-hera``, ``-kernel <firmware ELF>``) with a link socket
and give the camera's QEMU the matching card. The chip is the server, so
start it first::

   qemu-system-nds32 -M atbm-hera -icount shift=auto,sleep=on \
       -display none -kernel iot.out \
       -chardev socket,id=hl,path=/tmp/hera.link,server=on,wait=off \
       -global atbm-hera-link.chardev=hl \
       -chardev socket,id=hu,path=/tmp/hera.uart,server=on,wait=off \
       -serial chardev:hu -serial stdio
   qemu-system-mipsel -M ingenic-t23 ... \
       -chardev socket,id=hl,path=/tmp/hera.link \
       -chardev socket,id=mcu,path=/tmp/hera.uart -serial chardev:mcu \
       -device atbm-hera-link-sdio,bus=msc1,chardev=hl

The card forwards SDIO function 1 and the vendor area of function 0 to
the chip's HIF block, takes the SDIO interrupt from it, and tells it of
CCCR and FBR writes. The UART between them is a plain chardev socket,
the camera's UART0 to the chip's UART1. ``power-pin``, ``reset-pin``,
``from-chip`` and ``to-chip`` (pins as ``32 * port + bit``, chip pads as
the chip's GPIO numbers) wire the camera's GPIO block to the chip's power,
reset and pads, and ``pad<N>=0|1`` drives a chip pad from the start or with
``qom-set``; the SDK's SDIO firmware sets its SDIO up only once the pad
numbered 24 is driven high (its wake level, in the firmware's GPIO
numbers). The same lines are named gpios of the card. The protocol
is in ``include/hw/misc/atbm-hera-link.h``.

The board models no radio: the firmware's lower MAC drives hardware with
no public description. For Wi-Fi, link the firmware with the stand-in in
``contrib/atbm-hera-lmac/``, which hands its WSM messages to the board's
paravirtual LMAC port; the port takes the next ``-nic`` and answers as a
simulated access point (its ``ssid`` and ``psk`` properties).
Its README says how to build it from the chip's SDK.

Run the chip with ``-icount shift=auto,sleep=on``: without it the chip's
time follows the host's, and its watchdog resets it whenever its process
falls a few seconds behind, which a loaded host does to it. The camera
runs in real time. The ATBM6461 pairs the same way, ``-M atbm6461`` with
the chip's flash image as ``-drive if=mtd``; the host driver needs no
pad numbered 24 there.

When the chip resets, its own firmware's watchdog or reboot included, the
board of a real camera cuts the camera's power with it, and the camera's
driver has no way to follow the chip that restarted under it. The chip
tells the card (the reasons are a reset the firmware asked for and a
watchdog's last stage), and ``on-chip-reset`` says what the card does:

``ignore``
   nothing (the default): the camera runs on, as it did before the
   message existed
``card-reset``
   the card leaves the bus, starts over, and comes back after
   ``reinsert-ms`` (200) of virtual time, with the host's card-detect
   line moving, and ``cd-pin`` (a camera pin, low while the card is in)
   following it; the kernel must watch that line to enumerate it again
``soc-reset``
   the whole camera resets and boots again, as the real board does

A chip that reboots again and again starts each time as from power-on,
but for its flash, which keeps what the firmware writes: the 6461's
saves its configuration there and then runs another way, which ends in a
crash without the BLE core. ``-global atbm-hera-nor.restore-on-reset=on``
puts the flash back as it was loaded at every reset.

The chip's first word after it starts is not acted on in any mode. A
camera or a chip of an older build ignores or is not sent the message
(it is sent only to a card that says in its hello that it takes it).

The chip sleeps the way its SDK has it sleep: the firmware's idle hook
puts it in light sleep (the CPU and the timers off, the memories, the
GPIOs and the Wi-Fi association kept) until an RTC alarm, a wake pin or
a frame for it wakes it, and it then resumes through its own retention
code; ``AT+DEEP_SLEEP`` powers it down to boot again through the ROM and
its bootloader. A sleeping chip uses next to no host CPU. With the
stand-in lower MAC the port holds what the access point sends while the
chip sleeps and wakes it for a data frame. ``-machine pir-pad=<pad>``
gives the chip a PIR on that pad, whose level is the machine's ``pir``
property (``qom-set /machine pir true``); ``charger-pad`` and ``charger``
are the same for a charger's detect line. On the camera's card,
``host-power-pad=<pad>`` makes that chip pad the camera's power switch,
as the SDK's SDIO demo can use its pad 25: low stops the camera, high
boots it again. The power controller's registers, and what is
inferred about them, are described in ``hw/misc/atbm-hera-smu.c``.
