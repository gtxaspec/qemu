..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _ingenic-wifi:

Ingenic Wi-Fi
=============

AICSemi's AIC8800, AIC8800D80, AIC8800D40L, AIC8800DC and AIC8800DW,
AltoBeam's ATBM60xx, Broadcom's BCM43438 and BCM43436, HiSilicon's Hi3881
and WS73V100, Huge-IC's TXW901U, iComm-semi's SSV6155P, SSV6158 and SSV6355,
MediaTek's MT7601U, Ralink's RT5370, Realtek's RTL8189FS, RTL8189ES, RTL8192FS,
RTL8188FU, RTL8188EUS and RTL8733BU, Seekwave's SWT6621S, WuQi's
WQ9001 and ZTop's ZT9101 chips are emulated as their Linux drivers see them, with a WPA2
access point on the air for the camera to join.
The firmware a driver uploads is accepted and ignored; the model
answers in its place. SDIO parts go on
the controller the camera wires them to, usually ``msc1``: the MSC on the
T10 to T31, the SDHCI on the T32, T33, T40 and T41. USB parts go on the
OTG port, with ``port=1`` so no hub comes between:

.. list-table::
   :header-rows: 1

   * - Device
     - Bus
     - Driver (thingino package)
   * - ``aic8800``
     - USB
     - aic8800 with the AIC8800 USB model (cameras named aic8800d)
   * - ``aic8800d80``
     - USB
     - aic8800 with the AIC8800D80 USB model (cameras named aic8800u)
   * - ``aic8800d40l``
     - USB
     - aic8800 with the AIC8800D40L USB model: A69C:8D40 as its boot ROM,
       A69C:8D41 once the firmware runs, which the D80 driver takes for a D80
       and a D81; the chip id is the SDIO D40L's below
   * - ``aic8800d80-sdio``
     - SDIO
     - aic8800 with the AIC8800D80 SDIO model (cameras named aic8800d40)
   * - ``aic8800d40l-sdio``
     - SDIO
     - the same chip answering as a plain U02 (revision byte 3), for a 2024
       vendor BSP that knows no H variant: the eufy T8416's ``aic8800_bsp``
       reads the H variant's 0xc3 as an unsupported revision and asks for
       ``fw_patch_table.bin`` instead of the ``_8800d80_u02`` tables (the
       reboot loop of its app)
   * - ``aic8800dc``, ``aic8800dw``
     - USB
     - aic8800 with the AIC8800DC USB model (cameras named aic8800dc; a DW is
       a DC without Bluetooth)
   * - ``atbm6031``
     - SDIO
     - atbm6031, and atbm6031x built without Bluetooth (the Wi-Fi-only
       firmware)
   * - ``atbm6031x``
     - SDIO
     - atbm6031x built with ``BR2_PACKAGE_THINGINO_BLUETOOTH`` (the Eufy
       T8410C BLE profile): the 6031X die the driver tells by its efuse, with
       a BLE controller (below)
   * - ``atbm6041``
     - SDIO
     - wifi-atbm6041 (its 60xx driver downloads firmware); the eufy T86P2's
       atbm6041_wifi_sdio (IoT firmware, nothing downloaded)
   * - ``atbm6441``
     - SDIO
     - wifi-atbm6441 (the Jooan S7-U's IoT driver), with the MCU below
   * - ``atbm6062s``, ``atbm6162s``
     - SDIO
     - atbm6062s, atbm6162s (Wi-Fi 6 driver); the 6162S answers as a Pan v4
       unit does: chip version 0x30, extended capabilities 2, efuse trims 5,
       0x38, 5, 6, 6, 0x25, 0, 0 and then ``mac=`` (the MAC is the property,
       52:54:00 by default)
   * - ``atbm6012b``, ``atbm6012bx``, ``atbm6032``, ``atbm6132u``
     - USB
     - same names
   * - ``atbm6062u``, ``atbm6062cu``, ``atbm6132cu``, ``atbm6132cu-6162``
     - USB
     - same names (Wi-Fi 6 driver)
   * - ``mt7601u``
     - USB
     - mt7601u, mt7601sta (MediaTek's STA driver; cameras named mt7601,
       mt7601u, mt7601sta)
   * - ``rt5370``
     - USB
     - rt2800usb (the in-tree rt2x00 driver, thingino's wifi-rt5370; cameras
       named rt5370), station mode with the chip's hardware CCMP keys; the
       3.10 driver's "TX status timeout" lines under load are its 100 ms
       limit on a busy CPU, no frame is lost
   * - ``zt9101``
     - USB
     - zt9101_ztopmac_usb (thingino's wifi-zt9101; cameras named zt9101uv20),
       as station and access point with the chip's CCMP keys; a ZT9101UV20,
       or with ``version=30`` a ZT9101UV30, which loads the driver's other
       firmware. As an access point that hears no frame (18 s with no
       station, 90 s with a silent one) the driver restarts the chip, and a
       joined client joins again
   * - ``rtl8189fs``, ``rtl8189es``, ``rtl8192fs``
     - SDIO
     - rtl8189fs, rtl8189es, rtl8192fs (cameras named rtl8189ftv, rtl8189etv)
   * - ``rtl8188fu``
     - USB
     - rtl8188fu (cameras named rtl8188ftv)
   * - ``rtl8188eu``
     - USB
     - rtl8188eus (cameras named rtl8188eu, rtl8188eus)
   * - ``rtl8733bu``
     - USB
     - rtl8733bu (cameras named rtl8131bu, rtl8731, rtl8731bu)
   * - ``bcm43438``, ``bcm43436``
     - SDIO
     - syn4343 (the A1 and B0 parts; the driver picks the firmware by
       revision)
   * - ``bcm43362``
     - SDIO
     - the AP6181's chip, with the in-tree brcmfmac (firmware
       brcmfmac43362-sdio)
   * - ``hi3881``
     - SDIO
     - hi3881 (its access point is ap0)
   * - ``ssv6155p``
     - USB
     - ssv6x5x with SV6155P or SV6256P (cameras named ssv6155, ssv6155p,
       ssv6256p)
   * - ``ssv6158``
     - SDIO
     - ssv6158
   * - ``ssv6355``
     - USB
     - ssv6x5x with SV6355
   * - ``swt6621s``
     - USB
     - swt6621s (its boot ROM leaves the bus after EXEC, back with four
       interfaces)
   * - ``txw901u``
     - USB
     - txw901u (its boot ROM runs the firmware with a reset, back on the bus)
   * - ``wq9001``
     - USB
     - wq9001 (its own access point is wlan1)
   * - ``ws73v100``
     - USB
     - ws73v100 (its boot ROM leaves the bus on QUIT, back with five
       endpoints)

The Bluetooth LE controller of the ``atbm6031x`` and of the Wi-Fi 6 parts
(``atbm6062s``, ``atbm6162s``, ``atbm6062u``, ``atbm6062cu``, ``atbm6132cu``,
``atbm6132cu-6162``) answers the HCI packets the driver's BLE host (NimBLE in
user space, over ``/dev/atbm_ioctl``) sends in WSM request 0x900, with command
complete and status events in 0x904 and events and ACL data in 0x903, each
led by the HCI packet type. It takes the host's start-up commands (reset,
event masks, local version and features, buffer sizes, LE features, BD_ADDR,
the last the chip's MAC reversed), legacy advertising (random address,
parameters, data, scan response, enable), scan parameters and enable (no
device is ever reported), the address resolution enable and clear, any
vendor command (accepted: the stock Wyze Bulb Cam's host sends two, 0xff01
and 0xff05, and scans every few seconds) and a disconnect, and it sends a
credit back for every ACL packet. The 6031X's driver waits for a confirm of
each packet; the Wi-Fi 6 drivers do not, and a confirm makes them warn. Its
version (5.0), features, buffer sizes (251 bytes, 8 packets) and connection
parameters (30 ms, 2 s timeout) are assumed, not measured. With
``ble-phone-ssid=`` (and ``ble-phone-psk=``, ``ble-phone-mac=``, else the chip's
MAC plus one) a phone connects 500 ms after the host starts advertising,
finds the Improv Wi-Fi service (its UUID) by ATT discovery, or leaves a
device that has none (the stock bulb's advertising has a name and a
manufacturer field only), subscribes to its state, error and result, writes
the Wi-Fi settings command, and disconnects once the state turns to
provisioned. What a phone's own stack would add (pairing, fragmented ATT
PDUs, scan reports, several connections, connection updates) is not
modelled.

``atbm6132cu-6162`` is the ATBM6132CU part paired with Bluetooth, which
takes USB id 0x6162 in place of 0x6055 (the atbm6132cu package with its
6162 option).

The USB parts reset their firmware with the machine. A camera's chip has a
supply of its own (the W7's enable pin is a GPIO of the SoC, which the
reset leaves alone as far as is known), and on the Wansview W7 (T31L,
ATBM6012B, kernel 7.4 or 3.10) a ``reboot`` with the module loaded hangs the
board until it is power cycled, while after ``rmmod`` or with a ``.shutdown``
that does the driver's handshake it restarts. ``keep-state=on`` on a USB
part leaves the firmware running over a bus reset, with what it had
queued: the first read of bulk IN after the reboot returns the old startup
indication, until the driver holds the CPU. It also puts the address of the
shutdown mailbox into the startup indication (the driver does the handshake
only when it is not zero): the host writes 0x87690121 there and rings
EP0, the firmware stops, nothing more is queued and the answer 0x87690122
is read four bytes on. The mailbox address is a guess (the words are the
driver's). The model does not hang: where the board hangs, whether in the
restart or in the next boot, is not known, and a guest with the property on
reboots as it does without it. The default is the firmware reset with the
machine.

The ATBM6041 and ATBM6441 are AltoBeam's Hera parts, chip version 0x64.
Their own firmware runs from flash, which is what their IoT drivers
(eufy's atbm6041_wifi_sdio, thingino's atbm6441_wifi_sdio) take for
granted: nothing is downloaded, four messages the driver drops come
first (once after power: the I/O reset a host enumerates the card with
does not restart the firmware), and the host hands the firmware an SSID and a key in a join
request and hears the outcome in an event, scans and checks its
keep-alive the same way. The firmware has a network stack of its own:
once the link is up it takes a DHCP lease on ``netdev``, and the event
that tells the host of the connection comes with that lease in it
(address, mask, gateway, name servers), which is where a camera's
interface gets its address. With no DHCP server behind the access point
the firmware keeps asking and the host hears of no connection. Two requests the firmware takes without an
answer, and so does the model: the host's word that its network is up
(0x3d) and data for the firmware's application (0x28). The firmware
has 32 input buffers, and tells the driver how many it has posted again
in an event (id 3) each time ten more are: after the host read a
request's answer, or at once for a request without one. A host config
request (0x05) with bit 0 of its first flag word turns the event off. A
6041 whose driver does download firmware (the
60xx one) gets the 60xx model's dialect instead; the chip tells by the
download. The 6441 adds the MCU of a battery camera: ``chardev=`` is the
UART it reports on (0x7b frames: PIR motion, the charger, a power info
request answered with ``battery=`` and ``battery-mv=``), and the GPIO lines
``pir`` and ``charger`` in and ``wake`` out. While the host sleeps (a power
save mode of light sleep or deep) the chip wakes it, over ``wake`` and with
an event that says why, for the reasons the host allowed: the PIR, a
frame carrying the heartbeat's wake key, a keep-alive left unanswered.

The ATBM6461 is the 6441's successor in the Wansview A1, a T23 battery
camera with the chip on ``msc1``. Its driver is the IoT one, which
downloads nothing, but it sends the Wi-Fi 6 drivers' message header and
reaches the low-power core in the chip (the RTOS) through a general
command rather than over a UART. The command carries what the camera's
librtos library packs: a magic, the command id, a CRC and the payload.
What the model answers: the version (``qemu``), ``battery=``, ``battery-mv=``
and ``charging=`` as the battery status, the settings the camera writes
(PIR, detect range, RTC mode, upgrade interval, firmware date) read back
where the firmware reads them, and success to the rest.
A connect command (``wifi_connect`` in the camera's ``mcu_test``) joins the
``ssid`` network the way the IoT firmware's join does. The driver reads no
chip version; the model has a stock 6461's, 0xb3. The SDIO ID is the
6441's, which its driver accepts along with every other.

The RTOS has the camera's master watchdog, as the stock firmware (1.0.6u7)
has it: a 12 s timer that starts when the chip switches the SoC's supply
on, which is the machine's start here. Command 0x13 (``mcu_test --wdt_disable``, thingino's ``z7682_disable_wdt``) stops it, 0x12 starts it
over, 0x14 gives a period in seconds and 0x15 feeds a running one. Nothing
else does: the chip does not notice the SoC reboot, so a watchdog that was
stopped stays stopped and a running one keeps its deadline across a reset
of the machine. When it expires the firmware reboots the whole chip, the
SoC loses its supply with it and both start over with the watchdog armed
again; the model resets the machine at the expiry (a camera gets about
0.6 s more and then a second or two without power). ``mcu-wdt-ms=`` is the
period at the chip's start (12000; 0 is no watchdog), and
``on-chip-reset=ignore`` leaves the SoC running, as one fed from elsewhere
does: it finds the firmware restarted, the interface's registers reset and
a new startup indication (``soc-reset`` is the default). The timer runs on
the virtual clock, so it stops with the machine; a guest that never sends
0x13 (U-Boot's prompt, a failsafe shell, a kernel without the driver) is
reset every 12 s as the camera is, and ``mcu-wdt-ms=0`` is for those. The
real firmware on ``-M atbm6461`` does the same through its link
(``atbm-hera-link-sdio``'s ``on-chip-reset=``).

The RTL8192FS's efuse holds the device's ``mac``; its driver turns down a
locally administered address, QEMU's default 52:54:00 one among them,
and makes up one of its own. ``rtl8733bu`` is the family's Wi-Fi-only
part at 0BDA:F72B, as the RTL8731BU in thingino's cameras enumerates:
dual-band, no Bluetooth.

The Realtek parts come up with a plain module's efuse: the id, what the
driver needs of the part, the USB ids and ``mac=``. The 8188F family
(``rtl8188fu`` and the SDIO ``rtl8189fs``) carries only the id, the USB ids
and the MAC. A camera whose firmware reads more of its efuse than that
takes it from its own dump: ``efuse-file=<path>`` on any Realtek device is
a logical map as a driver reads it out, 1 to 512 bytes with 0xff for a
byte left unprogrammed (a shorter file is padded, a longer one or one
whose packets do not fit the physical efuse is refused). It replaces the
built-in map, so its id and MAC are the ones the guest reads and ``mac=``
is not overlaid.

The dump comes from the camera: ``iwpriv wlan0 efuse_get rmap,0,512`` prints
the logical map as hexadecimal bytes after a colon, the way a camera's own
scripts read it; strip the ``0x`` and the spaces and turn the digits into
bytes (``xxd -r -p``). A TP-Link Tapo camera such as the C210 (an
RTL8188FTV) needs it: its ``is_cal`` script wants a ``TP`` magic at logical
0x100 and compares the 20-byte device id at 0xea with the one in its own
factory-info sector, writing the efuse's over it when they differ. The
firmware also reads the chip's USB ``idVendor``/``idProduct`` from
``/sys/bus/usb/devices/1-1/``, so the part has to be the first device on the
OTG root port: give it ``port=1`` as above, or a hub answers there in its
place and the firmware takes it for an unknown chip. The camera rejoins
the network it was paired to, so its ``ssid`` and ``psk`` are that network's,
not a fresh one's:

.. code-block:: shell

   qemu-system-mipsel -M ingenic-t23 ... \
       -device rtl8188fu,bus=usb-bus.0,port=1,efuse-file=c210-efuse.bin,ssid=...,psk=...

The Broadcom parts are FullMAC: the model plays their firmware, joining
the access point itself and leaving the 4-way handshake to the camera's
supplicant. They ask for service on the SDIO card interrupt, or, once
the driver sets CCCR 0xf2, on a GPIO of their own, and are powered from
another: ``host-wake-pin`` and ``reg-on-pin`` on the SoC's GPIO controller,
39 and 48 by default as thingino's syn4343 package has them (-1 leaves
a pin unwired).

The SSV6355 is FullMAC too, its firmware played the same way; for an
access point of its own the camera answers the management frames.

So is the AIC8800D80. It comes up as its boot ROM, A69C:8D80, which
takes the firmware; started, the chip leaves the bus and comes back as
A69C:8D81, with two Bluetooth interfaces nothing drives. The
AIC8800D40L on USB does the same as A69C:8D40 and A69C:8D41, the ids its
D80 driver lists beside the D80's.

.. code-block:: shell

   # a T31 camera with an SDIO ATBM6031
   qemu-system-mipsel -M ingenic-t31 ... \
       -device atbm6031,bus=msc1,netdev=w0,ssid=thingino,psk=thingino123 \
       -netdev user,id=w0,hostfwd=tcp:127.0.0.1:2222-:22
   # a T23 camera with a USB ATBM6012B-X
   qemu-system-mipsel -M ingenic-t23 ... \
       -device atbm6012bx,bus=usb-bus.0,port=1,netdev=w0,ssid=thingino,psk=thingino123 \
       -netdev user,id=w0
   # a T32 camera with an SDIO ATBM6162S on the SDHCI
   qemu-system-mipsel -M ingenic-t32 ... \
       -device atbm6162s,bus=msc1,netdev=w0,ssid=thingino,psk=thingino123 \
       -netdev user,id=w0

The access point is ``ssid`` (default ``qemu``) on 2.4 GHz ``channel`` 6 with
BSSID ``bssid`` (default 52:54:00:77:69:01): open without ``psk``, WPA2-PSK
with CCMP when given a passphrase of 8 to 63 characters or a 64-digit
hex PMK. The camera scans and finds it, authenticates, associates and
completes the 4-way handshake; a wrong passphrase fails the handshake
after four tries and a deauthentication, as on a real access point. Data
then reaches the netdev as Ethernet frames, so ``-netdev user`` gives the
camera DHCP, DNS and host forwards. The access point takes one station
and speaks 802.11b/g only.

When the camera runs an access point of its own, as thingino's setup
portal does, a client can join it the way a phone would: give the chip
``client-netdev``, and ``client-mac`` set to the address that netdev sends
from. Once the chip has its BSS up, the client authenticates,
associates and carries the netdev's traffic. A user netdev on the
portal's subnet makes the client a host the portal can be reached
through, its MAC 52:55 followed by the ``host`` address:

.. code-block:: shell

   qemu-system-mipsel -M ingenic-t31 ... \
       -device atbm6031,bus=msc1,netdev=w0,ssid=thingino,psk=thingino123,client-netdev=c0,client-mac=52:55:ac:10:00:fa \
       -netdev user,id=w0 \
       -netdev user,id=c0,net=172.16.0.0/24,host=172.16.0.250,ipv6=off,hostfwd=tcp:127.0.0.1:8080-172.16.0.1:80

The portal then answers on port 8080, and what it is told takes the
camera onto the ``ssid`` network when it reboots. The client joins open
networks, and WPA2-PSK ones with CCMP on the chips that give it a
passphrase as ``client-psk``: the MT7601U, whose driver runs no open
access point, and the Hi3881.

``-trace 'wifi_ap_*'`` follows the station through the handshake and
``-trace 'wifi_client_*'`` the client through joining. Each chip has its
own: ``aic_*`` the AIC8800's firmware messages, frames, station state and
returns to the bus; ``atbm_*`` the ATBM driver's messages and register
traffic; ``rtl_*`` the Realtek chip's frames, channel changes and SDIO or
USB register traffic; ``bcm_*`` the Broadcom dongle's ioctls, events and
SDPCM frames; ``ssv_*`` the iComm-semi chip's host commands, or the
SSV6355's firmware messages and station state, its frames and USB or
SDIO register traffic; ``mt7601u_*`` the MT7601U's registers, MCU
commands, frames and channels; ``rt5370_*`` the RT5370's registers, frames
and channels; ``wq9001_*`` the WQ9001's firmware, IPC
messages, events, registers and frames; ``hi3881_*`` the Hi3881's
download, HCC packets, scans and frames; ``txw901u_*`` the TXW901U's boot
ROM, commands and frames; ``ws73_*`` the WS73V100's boot, HCC traffic,
messages and frames; ``swt_*`` the SWT6621S's boot ROM, commands,
events and frames; and ``zt9101_*`` the ZT9101's registers, firmware
download, MCU commands, keys, frames and channels.

``-d guest_errors`` names a transfer whose buffer a driver got wrong: the
MSC's descriptor DMA and the SDHCI's SDMA and ADMA log the address and
length of one that is not in RAM (what ``virt_to_phys()`` makes of a
pointer that was never a kernel address) or in the first page, where the
exception vectors are, by any address that memory answers at
(``ingenic-msc: DMA to 0x000004d8, 512 bytes: in the first page``). The
transfer still runs as the controller would run it; an SDIO driver
handed an sk_buff of another kernel's layout shows up this way. The
SDHCI's line is ``sdhci: DMA to 0x000004d8, 512 bytes: below the machine's first DMA address``: its ``dma-floor`` property is the lowest address a
buffer may have, one page on the Ingenic SoCs and 0, no such check, on
any other machine.
