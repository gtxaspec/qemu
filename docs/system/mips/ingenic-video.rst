..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _ingenic-video:

Ingenic video
=============

The camera pipeline of every T-series SoC and of the T40 and T41 is
emulated, from an image sensor on I2C through the ISP to the hardware
encoders, so the vendor drivers and ``libimp`` stream H.264, H.265 and
JPEG unmodified. Give the board its sensor with ``-device image-sensor``:

.. code-block:: shell

   ./qemu-bsp.sh -i thingino-t31.bin -V t31x -E "-device image-sensor,model=gc2053,bus=i2c0"

The sensor answers at its usual I2C address with the chip ID its vendor
driver probes for, and sends frames while that driver has it streaming.
On the T10 to T31 it answers only while its MCLK reaches it, as on
silicon: PA15 on pin function 1 (the vendor kernels' ``MCLK_PORTA``), and on
the T31 a CIMCDR divider that runs (its change enable written back to 0,
STOP clear, its source PLL on). ``reset=18o`` adds a reset pin that holds it
while driven active (``o`` for active low, ``O`` for active high);
``mclk-gate=off`` answers without the clock. The T32, T33, T40, T41 and A1
sensors answer as before: their MCLK pads are not known to the model.
On the T21, T23, T31, T32 and T33 it also needs its MCLK, which tx-isp
stops while the ISP is closed, and on all of them but the T21 a MIPI
sensor's frames need the CSI receiver out of reset, which tx-isp leaves
it only while the ISP is open. It sees eight colour bars over a luma
ramp, crossed by a white stripe every two seconds. Its options:

-  ``model``: cv2003, cv2005, cv8001, gc1084, gc13b0, gc2023, gc2053,
   gc2063, gc2083, gc3003a, gc4023, gc4653, gc4663, gc5603, gc5613,
   gc8613a, imx307, imx327, imx335, imx415, imx681, jxf22, jxf23, jxf28,
   jxf37, jxh42, jxh62, jxh63p, jxk04, jxq03, jxq03p, mis2008, mis20c1,
   os02b10, os02g10, os02n10, os03a10, os03b10, os04d10, os05a10, os08a10,
   ov2710, ov2735b, ov9712, ov9732, ov9750, ps5250, ps5260, sc1235,
   sc1a4t, sc2135, sc2232, sc2232h, sc2235, sc223a, sc2300, sc2310,
   sc231hai, sc2331, sc2332, sc2336, sc2336p, sc301iot, sc3235, sc3332,
   sc3335, sc3336, sc3338, sc401ai, sc4236, sc431hai, sc4336, sc4336p,
   sc438hai, sc500ai, sc5235, sc5336, sc8238, sc830ai or sc835hai (the
   imx335, imx415 and sc438hai as the SigmaStar Infinity6C drivers run
   them, see :ref:`SigmaStar Infinity6C <sigmastar>`)
-  ``bus``: the I2C bus the board's sensor sits on: ``i2c0`` on most
   cameras, ``i2c1`` on some T40 boards
-  ``address``: another I2C address, for a board that straps the sensor
   differently (the model's usual one by default): 0x36 for the imx327
   of thingino's T23, T30 and T31 drivers
-  ``fps``: the most frames a second the sensor sends, unset by default.
   Where the model knows its driver's modes (it has a line time) the frame
   rate follows the registers the guest wrote, frame length over line
   rate, so ``set_fps`` moves it. Up to 30 a second, and above that only in
   the modes whose rows say so, to 60 at most (the gc4653's 1080p and 720p,
   the gc4023's 120 fps window, the imx307's crop, the sc830ai's and
   sc4336p's 60, the sc3338's 100) or 45 (the T23 sc3336's table);
   elsewhere, and before a mode is written, 30. A mode above 30 loads the
   host (the 1280x360 window of the gc4023 at 120 fps is 4 times slower
   to boot and the guest never catches up), so ``fps`` given replaces the
   row's limit: ``fps=15`` for a host too slow for a mode, ``fps=120`` to let
   that window run. On a model with no line time it is the rate, above
   30 too
-  ``input``: the video input it feeds, 0 by default: on a board with more
   than one sensor, the VIC each sensor's frames go through. Input 1 sees
   the scene mirrored, 2 upside down and 3 both, so that a stream shows
   which sensor sent it
-  ``noise=on``: luma noise that changes every frame, for pictures an
   encoder cannot code small
-  ``light``: the scene's brightness in percent, 100 by default: a well-lit
   room. The cv2003, cv2005, gc2053, gc2063, gc2083, gc4023, gc4653,
   gc4663, imx307, imx327, imx335, imx415, jxf22, jxf23, jxf37, jxh42,
   jxh62, jxh63p, jxq03, jxq03p, mis20c1, os02b10, os02g10, os03a10,
   os03b10, os08c10, ov2735b, ps5250, ps5260, sc1235, sc1a4t, sc2235,
   sc223a,
   sc2300, sc2331, sc2332, sc2336, sc2336p, sc301iot, sc3235, sc3332,
   sc3335, sc3336, sc3338, sc401ai, sc4236, sc4336, sc4336p, sc438hai,
   sc5235 and sc5336 follow
   their exposure registers, so the picture brightens and darkens with
   what AE sets, in linear light, and AE answers ``light``; it can change
   while the guest runs (given ``id=cam``,
   ``qom-set /machine/peripheral/cam light 5`` for dusk)
-  ``mains-hz``: the mains the light runs on, 50 or 60, off (0) by default.
   The light then pulses at twice that (100 or 120 Hz) as
   ``1 - d cos(2 pi 2f t)``, a mean of 1 whatever the depth ``d``: a rectified
   sine (sin squared) at 100%. That shape is a choice, lamps differ. Each
   line takes in the mean of it over its own integration time, which starts
   at the frame's start (frame number times the frame period) plus the line
   number times the line time, so the picture, the ISP's statistics and the
   raw frames carry horizontal bands where the integration time is not a
   whole number of the pulse's periods, none where it is, and the bands
   drift from frame to frame by what the frame period leaves over. The
   integration time is the one the exposure registers have latched (two
   frames after the write, as on silicon), so it follows what AE or
   anti-flicker picks; it applies to the models ``light`` lists, once the
   guest has written an integration time. The picture's rows are taken as
   the frame's lines in order, blanking counted, and the line time is the
   model's. In WDR the long exposure's bands show in the fused picture and
   each exposure's alone in its own; the IR LEDs do not flicker. With it
   off every frame is as before
-  ``flicker-depth``: how far the light swings, percent of its mean, 100 by
   default, used with ``mains-hz``. Both can change while the guest runs
   (``qom-set /machine/peripheral/cam mains-hz 50``)
-  ``scene``: a YUV4MPEG2 file or FIFO to see instead of the bars (below)

A board's only sensor feeds whichever VIC its driver starts. The T40
also takes a second sensor, through VIC 1 into its second pipeline with
channels and statistics of its own, as an eufy T8416 runs its sc830ai and
sc3338 in its dual (allcached) mode:

.. code-block:: shell

   -device image-sensor,model=sc830ai,bus=i2c1 \
   -device image-sensor,model=sc3338,bus=i2c3,address=0x32,input=1

A third sensor (``input=2``, the T40's DVP port) feeds VIC 2, which has no
pipeline: its frames reach memory only raw, through the VIC's own capture,
as libimp's ISP bypass and tx-isp's ``snapraw`` take them (every VIC has
one: ``echo snapraw 0 1 > /proc/jz/isp/isp-w02`` saves a raw frame of
sensor 0). Raw frames are 16 bits a pixel, the sensor's bits at the top,
in the sensor's own Bayer order (below). Joint mode, two sensors'
pictures in one buffer, needs nothing more: the driver sets both pipelines' channels into it.

A T40's frame leaves its AF, ADR and defog statistics in memory beside
AE's and AWB's (pipeline 0's only), and its LCE and GSM histograms in the
RAMs behind 0x501a0 to 0x50218 (with two sensors, both pipelines'), in the
T41's layout: its driver unpacks them the same way and a T40XP's buffers
have those sizes, but what is in them was not compared. The driver works
on all five each frame, as it does on the part, which takes a guest more
of the host's time than AE and AWB alone. The LCE's local contrast curves
that come out of it do not change the model's picture.
When its driver stops the ISP with the sensor still sending, as the
gc4653's does, the rows of zones that had come of the last frame are in
memory and nothing follows: 0x24 bit 0 puts every register but the VICs'
back, so that a frame after the next clock-on finds no buffer
(``ingenic-isp-stop-test``). A driver that gives the buffers back before it
stops the ISP, as tx-isp does, has its next owner's memory written to
there, on the camera as here.

A T23 runs two or three sensors through its one VIC behind a MIPI switch,
the sensors taking turns frame by frame. Its dual-sensor tx-isp has the
VIC flip the switch itself, on the pin its ``mipi_switch_gpio`` parameter
names (GPIO 7 by default); given the switch's GPIOs instead (libimp's
``IMP_ISP_MultiCamera_SetSwitchgpio``, raptor's ``[mipi_switch]``, which a
third sensor needs), it flips those after every frame. A T23 with a
sensor on input 1 is behind a switch as it is, and the VIC-flipped one
needs nothing more than each sensor's ``input`` (an okam QC5's two
os02n10 on I2C0 and I2C1); give the SoC the switch's GPIO with
``-global ingenic-t31.mipi-switch=N`` (``mipi-switch2`` for a third sensor)
for the driver that flips GPIOs, each sensor's input the switch position
that selects it; each streams at half the rate given (a third with
three). A jooan W8U, its main sensor at 0 on GPIO 7:

.. code-block:: shell

   -device image-sensor,model=sc2336p,bus=i2c0,fps=30 \
   -device image-sensor,model=sc2336p,bus=i2c0,address=0x32,input=1,fps=30 \
   -global ingenic-t31.mipi-switch=7

Three sensors, as the T23 SDK 1.3.0's ``sample-Encoder-Treble-Ivdc`` runs
them on the dual-sensor tx-isp (switch GPIOs 6 and 7 in states 1, 2 and
3, all three mains over IVDC with ``direct_mode=3``; the sample's second
and third sensors moved from I2C1 to I2C0):

.. code-block:: shell

   -device image-sensor,model=jxh63p,bus=i2c0,address=0x40,input=1,fps=45 \
   -device image-sensor,model=jxh63p,bus=i2c0,address=0x42,input=2,fps=45 \
   -device image-sensor,model=jxh63p,bus=i2c0,address=0x46,input=3,fps=45 \
   -global ingenic-t31.mipi-switch=6 -global ingenic-t31.mipi-switch2=7

The driver counts each frame in two interrupts and puts a frame it was
not ready for into the other sensor's buffers, so here VIC 0 holds each
frame until the guest has served the last one, set each channel up for
the next sensor and queued its buffers: the frame rate follows the guest.
With the VIC flipping the switch, a guest that begins to later than the
frame was due has it skipped, as a T23N does, and the same sensor's next
one comes, on the sensor's own time (``-trace ingenic_isp_skip``). The part
wants the guest ready before the frame starts, 1.2 ms after the last with
two os02n10, which none is here: with two sensors it has until the frame's
end. With this driver on one sensor the part's own limit holds, 0.8 ms
before the first line.
The W8U's thingino profile streams all four channels as it is (direct
mode 0). In direct mode 2 the two 1080p mains share the IVDC ring, and
the frames wait for the Helix too (below): mains and subs come out at the
same rate, the guest's.

The T32, T33 and T32 Pro run up to four sensors through their two VICs,
each with two inputs behind a switch of its own: inputs 0 and 1 on I2C0
and I2C1 at the sensor's own address, inputs 2 and 3 on the same buses
at its second one (0x3f for a gc2063, 0x10 for a gc5613), as the SDK's
three- and four-sensor demos have them. The core
takes their frames in turn, one per start from the driver (0x2c on a
T32, its top register list on a T33 and a T32 Pro). The T33's three gc2063:

.. code-block:: shell

   -device image-sensor,model=gc2063,bus=i2c0 \
   -device image-sensor,model=gc2063,bus=i2c1,input=1 \
   -device image-sensor,model=gc2063,bus=i2c0,address=0x3f,input=2

The T33's and T32 Pro's cores hand the driver its defog statistics too:
once the driver has set its buffers (0xa210 to 0xa21c) the model fills
the next of them at each frame's statistics with three 21-bit sums (B, G
and R) for each of 10 x 18 zones and raises bit 10 of the system
interrupt (0x30028), where ``tisp_defog_get_data`` reads them. This follows
the driver alone: no T33 or T32 Pro has been measured for it, and 0xa20c
(the buffers less one) and 0xa208 (the sums' right shift) are taken to
work as the T41's 0xc28c and 0xc284 do (``ingenic-isp-stats-test``).

A T41's frame raises its interrupts in steps, two of the VIC (``isp-w02``)
and seven of the core (``isp-m0``), as a T41LQ counts them; a T41NQ counts
7.65 of the core. Each step waits up to 2 ms for the guest to serve the
last one, so a guest slower than the part counts most of them (6.0 to 6.5
of the core on a host that keeps up, 4 on one that does not), and a
frame's buffers are handed over a few milliseconds after they are filled.

A T31's core raises the end of a frame in steps that follow its clock, as they
come rows of its own apart, and its start 0.7 ms after the VIC's interrupt. A
T31X at 1440p and 30 fps counts 5.9 core interrupts a frame with the ISP at
300 MHz, 6.7 at 240, 7.1 at 200, 7.7 at 150 and 7.9 at 133, and one of the
VIC; the guest counts 6, 7, 7, 8 and 8. The steps wait for the guest in the
same way, but the channels' done come at their time whatever it has served, as
the driver has only until the next frame to queue a buffer. The start waits
for the VIC's interrupt to be served, as the core's handler would else clear
it: a slow guest counted as few as 7 of the VIC's a second. A T40's first
pipeline takes the steps of a T40XP, six of the core and two of the VIC; that
part counts 6.4 to 7.0 of the core, the guest 6.8 (``ingenic-isp-irq-test``).

A T32's, a T23's and a T21's take the steps noted at each run of the driver's
handlers on a T32LQ, a T23N and a T21N, the core's in rows of its own clock as
the T31's (``ingenic-isp-steps-test``). With several sensors on a T32 the bits
of a frame still come together, as they do on the parts not named here. A
frame of one streaming sensor, of the core and of the VIC:

.. list-table::
   :header-rows: 1

   * -
     - the part, with a streamer
     - the guest
   * - T32LQ
     - 6.6, 2.0
     - 5.0, 2.0
   * - T23N
     - 4.8, 2.0
     - 5.0, 2.0
   * - T21N
     - 3.2, 2.7
     - 3.0, 3.0

What a T32 has beyond the guest are the interrupts of its LSF (bit 30) and its
TMO's second pass (31), which the driver starts from the LCE's and the TMO's
statistics (8 and 9). Those are not modelled, nor are a T21's ADR and defog
statistics (20, 21), and their bits do not rise.

A T32's, a T40's and a T41's channel queues each finished frame's address
until the driver reads it, five at most. Their tx-isp reads one an interrupt
for some channels (the T32's all three with one sensor, the T40's 1 and 2,
the T41's 0 and 2), so where a guest serves two frames' interrupts as one,
an address stays behind until the stream restarts, and with two buffers the
stream runs at half its rate from there, or stops the second time, as on the
cameras; a T32's main over IVDC keeps its rate. The status word tells: the
channel's +0x7c, on a T32 +0x3c (0x133f023c is the T32's channel 1,
0x1331627c the T40's, 0x133f017c the T41's 0), keeps reading 0x100 in bits
11:0 where 0x001 is empty. A driver that reads until the queue is empty
recovers. The model is kinder in one thing: a buffer given back while a
frame runs still takes that frame, unless an address was left behind. And a
T32's next frame waits for a guest whose CPU the host kept from serving the
last one's; interrupts the guest itself holds off for a frame (some 40 ms at
30 fps, a long line on the serial console) cost what they do on the camera
(``ingenic-isp-done-test``).

The encoders behind them:

======================= ================= ==================
SoC                     Encoders          Output
======================= ================= ==================
T10, T20, T21, T23      HELIX             H.264, JPEG
T30                     HELIX, RADIX      H.264, H.265, JPEG
T31, T40                Allegro EL150     H.264, H.265, JPEG
T41                     Allegro EL200     H.264, H.265, JPEG
T32, T33, T32Pro, CW080 HERA, JPEG engine H.264, H.265, JPEG
======================= ================= ==================

The IPU blends ``libimp``'s OSD, and the ISP draws its own on the T23,
T32, T33, T40 and T41, as each of them draws it. In the ISP's direct
mode (``direct_mode=1``) the T23, T32, T33 and T41 send the main channel to
the encoder through the IVDC line ring rather than through memory. The
encoders run on the host CPU, so a 4K stream or a noisy one may come out
below the sensor's frame rate.
An H.265 picture is coded on several host threads, ``h265-threads`` on
``ingenic-avpu``, ``ingenic-hera`` and ``ingenic-radix`` (0, the default, is
the host's cores up to 8; 1 codes on the thread that was called alone):
rows of CTBs make their mode decisions and reconstruction in a wavefront,
a CTB once the row above has made the one to its upper right, while the
calling thread writes the bits in order. The stream is the same bytes at
any count. In a P picture a thread cannot know whether a neighbour ends
skipped or intra, so it goes on from what the entropy coder would most
likely decide, counting bits as it would write them; the coder checks each
block against its final neighbours and makes it again where they differ.
A block that skipping all but reproduces is left for the coder to make,
which it does only when it cannot show that skipping wins, so a still
scene costs little. On a 4-core host a thingino T32 with its 4K main
stream over IVDC (``direct_mode=1``) at 20 frames a second has them coded at
their rate with 4 threads and 19 with 2, where one thread of the former
coder took about 6 of every 20: the rest overflow the IVDC.
The ISP's frames run in QEMU's main loop: a frame the host takes longer
over than its period (two sensors of 8 and 3 megapixels, as an eufy T8416
boots with) is followed by an idle gap as long as the work, so the guest's
CPUs get at least half the host's time and the camera still boots. Under
``-icount`` the frames keep the sensor's period.

``silicon-time=on`` on ``ingenic-avpu`` (off by default) gives each H.264 and
H.265 job the part's own time in guest time, from START to its interrupt,
as measured on a T31X (a 1080p P picture: 16.2 ms in H.264, 19.2 ms in
H.265): while the host still codes a job whose time is up, the guest's
clock stands still. The encoder's jobs then take the part's time whatever
the host, and the guest runs slower than real time on a host slower than
the part. A thread of the encoder's own watches each job's time, stops the
clock as it comes and completes the job, so a main loop busy with an ISP
frame delays the interrupt neither in guest time nor in wall time. ``-trace ingenic_avpu_late`` gives each interrupt's delay in both, and ``-trace ingenic_avpu_done`` each job's completion in guest time, so a test can count
the frames in a second of guest time rather than of wall time.

The guest's own code still runs at the host's speed, in guest time: a T31X
coding 2560x1440 and a small stream at 30 fps has about 5 ms a frame for it,
so on a host slower than that it drops frames. With ``-icount shift=1,sleep=on`` as well, guest time follows the instructions the guest
runs and it holds the 30, slower than real time. Under qtest and ``-icount``
the main loop's timer keeps the job's time, and under ``-icount`` the CPUs
wait as the clock does.

``silicon-time=on`` on ``ingenic-hera`` (off by default, the T32 only) gives a
T32's jobs at least the part's time: H.264 from memory 1.69 us a macroblock,
and a main over IVDC until 55 lines after its frame's last, as measured on a
T32LQ. HERA codes one job at a time, so another channel's fits only into the
vertical blank or waits a whole main frame, and its buffer then misses the
next frame but one: a sub stream with two buffers loses every third frame if
the guest's threads are too slow for the blank (1.3 ms). A T32LQ lost them
under 7.4 (main 30, sub 20.0; 30.0 with libimp's ``FS(n)-tick`` threads at FIFO
priority 2) and none under the vendor's 4.4. The option doesn't show which
guest would: the model draws the main as its job starts, 4 to 5 ms of the
guest's CPU, and most runs lose the frames under either kernel. Without the
option neither does. A job the host codes slower takes longer: the guest's
clock doesn't wait for it.

An H.264 P picture is by default what the model began as: each
macroblock skipped, coded with no motion, or intra. ``h264-motion=search``
on ``ingenic-avpu`` and ``ingenic-hera`` (``off`` is the default) has it search
for motion as a T31's AVPU does (whole-sample candidates on a quincunx
lattice in a window of -16 to +15 samples round the last picture's vector
on a grid of 8, the neighbours' vectors, then two rings of quarter samples;
8x8 transforms; the vector buffer at entry word 0x2e then holds them, and
holds zeros without it). A macroblock P_Skip's vector leaves no level in is
skipped before any search, as the T31 does. Against 79 High sequences a T31
coded, QP 22 to 42, the model agrees with its choice of skip, coded and intra
on 90% of macroblocks of 41 of them and 86% of the 38 that move more, all of
which its rules were fitted to, with P pictures 1.01 and 1.02 times its bytes; the
stand-in's are 3 and 6 times too big. On a 4-core aarch64 host a stock T31LC at
QP 44 comes out at about two thirds of the stand-in's encoded frames.
``h264-threads`` (default 1, own property so the H.265
wavefront's count stays) spreads the search over that many threads at the
host's cores' expense, and did not raise the stock camera's frames. Use it
to check a stream's size or how a decoder takes a moving scene.
``h264-motion=fast`` makes the search's decisions without its scan: no motion,
the prediction, the last picture's and the neighbours' vectors, then a walk
from the best of them inside the same window where that does not match well.
On the same two sets it agrees on 90 and 84%, with 1.04 and 1.15 times the
bytes and a PSNR 0.2 to 0.3 dB below the T31's. A 1080p P picture at QP 28
takes a 2.1 GHz Xeon 15 to 37 ms, where the stand-in takes 16 to 78 and the
search 16 to 70; at QP 15, where little can be skipped, noise and motion take
up to 1.7 times the stand-in's time.
An H.265 P picture is by default each block skipped or intra, every vector
zero. ``h265-motion=search`` on ``ingenic-avpu`` and ``ingenic-hera`` (``off`` is the
default, and codes what it always did) has it search for motion as a T31's
AVPU does, as far as measured with synthetic pictures on one: whole-sample
candidates over 16 below to 15 above the window's centre, and a coarse
search at half size over 32 to 31, the centre being the vector the last
picture had at the same 16x16 on a grid of 8; the neighbours' and that
picture's vectors; a ring of halves and one of quarters. The coding blocks
are 32x32, or four of 16x16 where their vectors differ or a flat quarter
beside a textured one would take the textured one's quantization error;
each is skipped, merged with a neighbour's vector, coded as the difference
from the AMVP predictor (with or without a residual) or intra, by SSD and
bits. The streams decode bit for bit in ffmpeg: the merge, AMVP and temporal
candidates are those of a decoder for one reference picture, and the slice
header's temporal vector prediction is the T31's (the HERA's is assumed
alike). With a guest's ``mv`` buffer (entry word 0x2e) the model writes the
AVPU's records: four words for each 16x16 unit, in CTB order and the units of
a CTB in Z order, the first the vector (x in bits 0 to 15, y in 16 to 31, in
quarter samples) and the third 0x100 where the block is inter. The search
decides every block in order on one thread, by the bits the coder's contexts
make of it; the other ``h265-threads`` code the rows ahead of it by a guess of
those and leave it the vectors and residuals they found, so the stream is the
same on any number. A 1080p P picture at QP 28 takes a 2.1 GHz Xeon 119 to
239 ms on one thread and 56 to 93 on four, against 71 to 146 and 34 to 62
for the stand-in.
``h265-motion=fast`` (on ``ingenic-radix`` too) walks to the whole-sample
vectors, from the last picture's and at half size first, where the search
scans, and skips a CTB whose first merge candidate leaves no level before
it looks for a vector; it is the search in everything else. Against 95
sequences a T31 coded, of still, moving and noisy pictures, its P pictures
come to 1.14 times the camera's bytes (the search 1.04, off 7.8, and off
1.5 dB worse). It takes 24 to 75 ms and 15 to 31 where the search and off
take the above; on the clean bars at QP 15, where off skips nearly all, it
takes 36 and 30 ms to off's 31 and 21. Not modelled: partitions below the
coding block, bi-prediction and the T31's choice of when the record's 0x100
is set.
The HERA hands a picture over in the halves ``libimp`` asks for (250 KiB
each by default), stopping at each until ``libimp`` has copied it. A T33L's
core stops a little past a half, the bytes already in the next one and
counted in the length: ``bsfull-overshoot`` on ``ingenic-hera`` is how far,
33 by default (a T33L's first stop; 32 to 96 over the stops read), 0 for
a stop at the half's end (``ingenic-hera-bsfull-test``).
On the T33 and the T32 Pro, 0x10168 and 0x1016c read where the last
picture's reconstruction ended, in the ring where there is one: their
``libimp`` (2.0.2.1) reads the two after every picture and lists them as the
next picture's reconstruction address and then its reference. A T32LQ
reads 0 there, and so does the model's T32. The positions are the model's
own, where its rows ended: silicon compresses its reconstruction, and what
a T33L reads there was not captured (``ingenic-hera-odma-test``).
``capture=DIR`` on ``ingenic-avpu`` leaves each job's slice data, its NV12
source and its settings (and, for a job coded as H.264 or H.265, here and on
the Helix, HERA and RADIX, ``<name>-<seq>.rec``: its reconstruction as NV12 of
the picture's size, with the loop filter, which is what the next P picture
predicts from and what a decoder gives for the captured stream; a command
list of several slices leaves their data joined and a ``slices`` setting,
``first:rows:bytes`` for each); an H.264 job's settings carry ``mb_kind``, a hex
digit for each macroblock (0 I4x4, 1 I8x8, 2 I16x16, 3 P16x16, 4 skipped,
plus 8 for an 8x8 transform), which the byte-exact checks against silicon
read. ``x-h264-types=<digits>`` is for those checks only: a digit (0, 1, 2)
a macroblock in raster order forces the intra kinds an I picture codes,
silicon's own, so the slice data can be compared byte for byte; it is
not for guests.
Over IVDC a late picture is dropped, not delayed: the T23's driver
cancels a job that starts more than 500 lines into its frame (dmesg
``valid_data_line = ...``), 50 ms after it (``time = ...``) or after an
overflow (``overflow_cnt = ...``), and ``libimp`` then predicts the pictures
after it from the wrong rows of its reference ring until its next IDR.
So on the T23 a frame's lines wait for the Helix to take it, and the ISP
holds its next frame while the Helix codes the last (up to a frame time)
or the IVDC waits (up to 50 ms): the rate follows the encoder and the
guest, and a cancel comes from the guest falling further behind. The
OSD has to be the ISP's there: the frames reach ``libimp`` with no buffer,
at physical 0, and its IPU OSD writes over the kernel there.
``-trace 'ingenic_ivdc_*'`` shows each frame, how many lines in an encoder
took it and the line counts the T23's driver checks;
``-trace 'ingenic_helix_*'`` each Helix job's size, its source, reference
and reconstruction addresses, host time and macroblock counts.

How the stream leaves the camera is up to its firmware. A thingino
image with a wired interface serves RTSP on port 554: forward it when
QEMU starts (the Ethernet MAC takes the netdev ``n0``) and watch:

.. code-block:: shell

   qemu-system-mipsel -M ingenic-t31 -m 128M -display none \
       -drive file=fw.bin,format=raw,if=none,id=flash0 \
       -serial null -serial stdio \
       -netdev user,id=n0,hostfwd=tcp::8554-:554 \
       -device image-sensor,model=gc2053,bus=i2c0
   ffplay -rtsp_transport tcp rtsp://thingino:thingino@127.0.0.1:8554/ch0

Stream tap
----------

Whatever the firmware does with its streams, the encoders can write them
to the host, with nothing in the guest changed: a stock image whose
streams go only to its vendor's cloud is watched the same way. Set
``x-stream-tap`` to a directory on the encoder (the property is
experimental, and off by default; off, an encoder does nothing for it):

.. code-block:: shell

   -global ingenic-avpu.x-stream-tap=/tmp/tap     # T31, T40, T41
   -global ingenic-helix.x-stream-tap=/tmp/tap    # T10 to T30, the T41's JPEG engine
   -global ingenic-hera.x-stream-tap=/tmp/tap     # T32, T33 (and ingenic-jpeg, its JPEG)
   -global ingenic-radix.x-stream-tap=/tmp/tap    # T30's H.265

Each stream the guest codes becomes ``<encoder>-<n>.h264``, ``.h265`` or
``.mjpg`` there (JPEG files back to back; a snapshot is one), ``<n>`` counting
the encoder's streams from 0 in the order their first pictures are
written. The file grows with every picture; follow it with

.. code-block:: shell

   ffplay -f h264 -follow 1 -i file:/tmp/tap/avpu-0.h264

or make a FIFO at the stream's path first (``mkfifo /tmp/tap/avpu-0.h264``)
and play that. A FIFO gets pictures once a player has it open, from an IDR
picture on, and drops them, to resume at the next IDR picture, while the
player is behind: the guest never waits for it. A video file starts at the
first IDR picture that comes with its parameter sets.

The output is what the guest's application receives. A core writes only an
H.264 or H.265 picture's slice data; the parameter sets and the slice
header are libimp's, so the tap joins both:

-  AVPU (T31, T40, T41): libimp writes the headers into the stream buffer
   right before the slice data's offset (the command list's), H.264 before
   the job (``0x220`` bytes are left for them), H.265 after it. The stream is
   the command list's channel buffer.
   libimp writes an H.264 IDR picture's PPS extension byte (High profile)
   some time after the job, so a High profile IDR picture waits until its
   PPS is whole (seen on a Wyze Cam 4's second stream: its PPS lacked the
   byte in the tap's first looks and had it in what the guest's streamer
   handed out).
-  HELIX (T10 to T23, T30 JPEG), HERA (T32, T33), RADIX (T30): libimp keeps no
   header in front of the core's window. It copies the slice data (the
   window is shared by all channels) and builds the NALs, with the 03
   bytes, in its own stream buffer. The tap finds the escaped slice data in
   the guest memory written since its last look, and takes the NALs' start
   code and header from before it. Where libimp's ring is in user-space
   pages (the T30's SDK demo), the picture lies in pages that are not next
   to each other in RAM, and the tap follows it from each page to the one
   that starts with the next bytes. The stream is the
   channel's reconstruction ring (HELIX where it has one). Where the core
   adds the 03 bytes itself (the T33's HERA lists ask for it), libimp adds
   none and the tap looks for the slice data as the core wrote it.
-  JPEG: the AVPU and the T32's engine write the whole file. HELIX writes
   the scan; libimp's JFIF header and EOI are found round it.

A picture is written once the bytes before its data are a slice NAL's start
code and header (for H.265 one a decoder takes as the first slice of a
picture: libimp may copy the data a moment before it writes the header, and
what the buffer held then can look like a start code), with the parameter sets that go with an IDR picture
(``ingenic_enc_tap_*`` trace events show each picture and each drop); one
that does not show up in memory within 8 seconds of guest time is dropped
with a warning (a busy host starves the guest, and libimp hands a picture
over more than a second late then; the trace shows how long each waited). Streams that share an encoder and a size, on an encoder
that cannot tell them apart (a HELIX without a ring), are one stream. On,
the tap costs a copy of each picture, a look at the pages written in the
last 2 ms of guest time, and the guest's first write to each page after a
look going the slow way.

Frame tap
---------

The ISP's pictures can be written to the host the same way, ahead of any
encoder: each ISP channel's picture and the raw frame of each VIC. Set
``x-frame-tap`` to a directory on the ISP (experimental, off by default; off,
the ISP does nothing for it and renders nothing extra):

.. code-block:: shell

   -global ingenic-isp.x-frame-tap=/tmp/tap       # T21 to T41, and the T30's multi-scaler
   -global ingenic-t20-isp.x-frame-tap=/tmp/tap   # T10, T20, and the T30's Apical core

A T30 has both devices: the channels come from the multi-scaler
(``ingenic-isp``), the raw frame from the Apical core (``ingenic-t20-isp``).

-  ``isp-<pipe>-<chan>.y4m``: each channel's picture as the ISP puts it out
   (its crop window of the scaled frame, with the overlays), the NV12 the
   guest's buffer gets written as a YUV4MPEG2 stream, 4:2:0 planar, at
   the sensor's frame rate. A channel an IVDC takes straight to the encoder
   (direct mode: T23, T32, T33, T41) writes no buffer, but its picture is
   drawn for the tap all the same. A T10 or T20's channels are its FR, DS1
   and DS2 writers, 0 to 2. An ISP with one pipeline (all but the T40)
   takes several sensors' frames in turn through it, so ``<pipe>`` is the
   sensor's input there: ``isp-1-0.y4m`` is the second sensor's main channel.
-  ``raw-<n>-<W>x<H>-<pixfmt>.raw``: the frame VIC ``<n>`` takes from the
   sensor, as 16-bit little-endian samples, frames back to back, the
   sensor's bits (the VIC's 8, 10 or 12) left justified in 16 with the low
   bits 0, the way the VIC's raw capture writes them. ``<pixfmt>`` is ffmpeg's
   name for the sensor's Bayer order, such as ``bayer_bggr16le`` (on a T10,
   T20 or T30 10-bit samples, before any black level or gain).

A file starts with the channel's or VIC's first frame and grows with each
one. A new size (the guest reconfigures a channel) goes on in a new file:
``isp-0-0-1.y4m``, the next size in a ``.raw``'s name. Play them while the
guest runs:

.. code-block:: shell

   ffplay -follow 1 -i file:/tmp/tap/isp-0-0.y4m
   ffplay -follow 1 -framerate 25 -f rawvideo -video_size 1920x1080 \
       -pixel_format bayer_bggr16le -i file:/tmp/tap/raw-0-1920x1080-bayer_bggr16le.raw

The raw file's size and pixel format are in its name; ffmpeg and ffplay
debayer it themselves (``-pixel_format bayer_bggr16le``). The y4m header
carries the sensor's frame rate, so a channel that drops frames plays
faster than the guest sees it. At 1080p a file grows by 3 MB a frame (raw:
4 MB) as fast as the guest runs, so for more than a few seconds use a FIFO
(below) and a player or ``ffmpeg -frames:v N``.

A FIFO made beforehand at ``isp-<pipe>-<chan>.y4m`` or ``raw-<n>.raw`` is used
instead of a file: it gets the stream (a ``.y4m`` with its header first) once
a reader has it open, drops a frame that finds the last not yet read, and
never makes the guest wait. ``mkfifo /tmp/tap/isp-0-0.y4m`` and then
``ffplay /tmp/tap/isp-0-0.y4m``, or
``ffmpeg -i /tmp/tap/isp-0-0.y4m -frames:v 5 f%02d.png`` for five frames.

Cost: off, nothing. On, each channel's picture is copied (and converted to
planar); the raw frame, and the picture of a channel an IVDC takes, are
rendered a second time, which at 1080p and up can take longer than the
guest's frame time. A render over 10 ms of host time is followed by a pause
as long, in which those frames are skipped, so the tap takes half the host
at most; on a slow host the raw file has fewer frames than the guest's VIC
saw. A FIFO or file nobody reads is not written to.

Scene from a video
------------------

With ``scene=`` the sensor sees a video instead of the bars, in every
picture the guest gets: each ISP channel, the raw Bayer frames, the AE
and AWB statistics, and so what the encoders code. The source is
YUV4MPEG2, 4:2:0, the format the frame tap writes; ffmpeg decodes
outside and QEMU takes no decoder. The bars stay the default, and show
too until a FIFO's first frame arrives.

A file loops, the guest's frame n showing the file's frame n modulo its
frames, so a run repeats exactly:

.. code-block:: shell

   ffmpeg -i clip.mp4 -vf fps=25 -pix_fmt yuv420p -f yuv4mpegpipe clip.y4m
   -device image-sensor,model=gc2053,bus=i2c0,fps=25,scene=clip.y4m

A FIFO is live: a thread of the model reads it as ffmpeg writes, keeps the
latest frame and a partial frame until it completes, and takes up a writer that goes
away and comes back (the picture stays as it was meanwhile; a new header
may change the size). The guest never waits on it. Start the writer
before or after the guest; ``-re`` keeps ffmpeg at the video's own pace,
as a camera is:

.. code-block:: shell

   mkfifo /tmp/scene.y4m
   -device image-sensor,model=gc2053,bus=i2c0,fps=25,scene=/tmp/scene.y4m
   ffmpeg -re -stream_loop -1 -i clip.mp4 -vf fps=25 -pix_fmt yuv420p \
       -f yuv4mpegpipe -y /tmp/scene.y4m                  # a video file
   ffmpeg -re -loop 1 -i face.jpg -vf fps=25 -pix_fmt yuv420p \
       -f yuv4mpegpipe -y /tmp/scene.y4m                  # a still picture
   ffmpeg -f v4l2 -i /dev/video0 -vf fps=25 -pix_fmt yuv420p \
       -f yuv4mpegpipe -y /tmp/scene.y4m                  # a USB camera
   ffmpeg -rtsp_transport tcp -i rtsp://camera/stream -vf fps=25 \
       -pix_fmt yuv420p -f yuv4mpegpipe -y /tmp/scene.y4m # a camera's stream

Each render takes the frame at the size it asks for (main, sub and raw
from one source), averaging the source pixels each lands on, so a source
of the main channel's size and aspect shows undistorted. The light and
its ramp, ``kelvin``, IR and the IR-cut filter, ``noise``, ``sensor-noise``,
each input's mirror and flip, ``stamp`` and ``info`` apply on top, as on the bars;
``object`` is the bars' and ``grey`` replaces the scene. A file or stream that
is not 4:2:0 YUV4MPEG2 is refused at start (``-pix_fmt yuv420p``).

Raw frames (the VICs' raw capture, the T41's and T32's raw WDMA, a T10's,
T20's or T30's raw writer, the frame tap's ``.raw`` files) come in the
sensor's own Bayer order, as on silicon, where the ISP's order register
changes nothing in the raw frame. Each model
has the order its vendor drivers give for the unmirrored, unflipped
readout (BGGR for most, RGGB for the gc2053 and gc4023, GRBG for the
gc4653); ``bayer=rggb``, ``grbg``, ``gbrg`` or ``bggr`` sets another. A real
sensor's order moves with its own mirror and flip, which the model does
not follow.

The ISP core's own order register sets the order its demosaic works in,
and the pictures follow it, as measured on a T31X, a T41NQ and a T40XP: a
T31's and T23's 0x008 and a T41's and T40's 0x088, bits 4:0, code 0 RGGB,
1 BGGR, 2 GRBG, 3 GBRG (a T41's and T40's 0x008 is not it and reads 0; a
T40's 0x078 reads 0 too). A T21's 0x008 and a T32's and T33's 0x078 are
that register on the drivers' word and by the values and masks a T21N and a
T32LQ read back (0x008 keeps 5 bits; 0x078 and 0x088 keep bits 4:0, 8, 9,
12, 16 and 20), but their sensors' test patterns (a grey ramp) show no
order, so the effect there is assumed, as is the T33's. A T33's driver
writes it to 0x08 instead in its IPC mode, which is not modelled. A T40's
2 and 3 are not told apart on silicon (its sensor is RGGB, and both turn it
magenta). An order that is
not the one the sensor's driver says gives what a demosaic in it makes of
the frame: red and blue swapped when the greens stay where they are, a
magenta cast when they move. The NV12 channels, the statistics and the
RDMA's frames follow; the raw taps stay the sensor's. Codes of 4 and up
are accepted and do nothing (``-d unimp``). The order counts once the guest
has written the register; a guest that never does gets the sensor's.

The driver's order is the model's for most parts. For those whose drivers
switch the media bus code with the flip (jxf37, jxh62, jxf22, os02g10,
os02n10, os03b10, ov2735b, gc2023, cv2003, cv8001) it follows the flip registers the guest has
written, as the drivers' set_vflip say, the 3.10 and 4.4 ones both where
they differ, so a sensor flipped before streaming or as it runs keeps its
colours and an order written as frames run shows, as it does on silicon.
The unflipped order counts as well on a flipped sensor, as some drivers of
the same sensor (the jxf37p's, the jxf23's 3.10 one) flip and keep it.
The gc5603's code also goes with its mode (GRBG, but BGGR in the T41's
2960x1666 and 40 fps modes), which the model does not tell: both count as
what its driver says. A sensor's ``bayer=`` that its guest's driver does not
say now shows on the parts that follow the register (the driver's order is
the table's, not the property's).

The T10's, T20's and T30's 0x80018 (the Apical core's order: 0 RGGB, 1
GRBG, 2 GBRG, 3 BGGR; a T30X's driver writes the same, and a T30X also
reads 1 in 0x008) keeps its low two bits (measured on a T20X and a T30X) and
moves no picture: the SC4236's and JXF23's test patterns are grey or not
found, so what the demosaic does with it is unmeasured. The A1 has no ISP
(``ingenic-isp-bayer-test``).

.. _ingenic-video-text-over-the-picture:

Text over the picture
---------------------

``info=on`` writes over the sensor's picture what it was taken from: the SoC,
the sensor's model, the size the video input takes, the frame rate the
sensor is set to (by the guest's registers, or ``fps=``) and the one measured
in guest time over the last second, the frame's number, and the integration
time and gain the guest set for that frame (in WDR, the long exposure's).
What is not known is left out, such as the exposure of a sensor whose
registers are not modelled. The text grows with the picture and stands on the
edge between the bars and the ramp, upright on a mirrored input too; in a
picture under 368 columns or 154 rows it is moved or cut off.

.. code-block:: shell

   -device image-sensor,id=cam,model=gc2053,bus=i2c0,info=on

In the monitor ``qom-set /machine/peripheral/cam info on`` (or ``off``) switches
it while the machine runs. ``vendor=`` and ``soc=`` replace the names the machine
gives; an empty one is left out.

AE and AWB measure the picture without the text, and so do the AF and motion
statistics of the T10, T20 and T30 and the WDR statistics of the T31 and T41.
The other statistics (AF, tone mapping, defog), raw frames and the guest's
own motion detection see it. A ``usb-uvc-camera`` with ``sensor=`` shows it
without the size and the rates, unless the SoC's video input takes the same
sensor.

Lens and autofocus
------------------

``lens=on`` makes the picture as sharp as the lens is well focused. The focus
and the zoom are places in steps from the lens' stops, the best focus follows
from the zoom and the subject's distance, and the picture is blurred (a box
blur of the luma and the chroma) by an amount that grows with the distance
from it; every statistic that reads the picture follows. With ``texture``, the
AF sums of the T31, T23, T21, T32, T40 and T41 and the zone contrasts of the
T10, T20 and T30 each have one peak over the focus' whole travel, at the best
place, falling off to both sides (``ingenic-sensor-lens-test`` reads them in the
ISPs' registers; a guest's own autofocus has been run on a T31 only, below).
Without ``lens`` and ``texture`` the picture is as it was, byte for byte, at no
cost.

.. list-table::
   :header-rows: 1

   * - Property
     - Meaning
   * - ``lens``
     - blur the picture by the focus' error
   * - ``focus``, ``zoom``
     - the lens' places in steps, ``qom-set`` at run time
   * - ``subject-distance``
     - the subject's distance in mm (0: far away); a nearer subject needs the
       focus further out, more so with the zoom in
   * - ``lens-blur``
     - the blur radius for a step of error, in 1/1000 pixel at 1920 pixels
       across (150 by default), growing with the focal length
   * - ``texture``
     - luma levels of hard-edged texture (blocks of 1 to 64 pixels) added to
       the bars' picture, so that there is something to focus on; 0 (off) by
       default, 40 is plenty

The curves are invented, not measured on a lens: a 4x zoom of 400 steps over
2.8 to 12 mm, the focus' step 10 micrometres, and a tracking curve (the best
focus at the zoom's every place for a far subject) fitted to where a Vanhua
Z55D's stock firmware drives its focus motor along the zoom. The field of
view does not change with the zoom (that would need the picture resampled
every frame), nor does the light. With a still scene (``motion=off``) a
blurred picture is kept, for each of four sizes it is drawn at, until
something changes; a moving one is blurred every frame. With ``texture=40`` a
T31X guest at 1920x1080 needed about 20 ms a frame for the ISP's work with a
still scene and 30 ms with a moving one, against 11 ms without the lens:
its main stream fell from 28 to about 19 and 13 frames a second on a 4 CPU
host. Without ``lens`` nothing is lost.

``ms419xx`` takes ``lens=<the sensor's id>`` with ``lens-zoom=`` and ``lens-focus=``
naming the motor (0 for A and B, 1 for C and D) that moves each: its
position in ``lens-step`` units (64 by default, the vendor's step) is the
lens' place, and ``lens=on`` is set on the sensor. A chip's two motors may be
the zoom and the focus, or each of two chips one; the sensor comes first on
the command line. A ``gpio-stepper`` does the same with ``lens=``, ``lens-axis=``
(``focus`` or ``zoom``) and ``lens-step=`` (its half steps to a step of the lens).
For a motor of another kind ``qom-set /machine/peripheral/cam focus 120`` does
the same.

.. code-block:: shell

   -device image-sensor,model=gc4653,bus=i2c0,id=cam,lens=on,texture=40,motion=off \
   -device ingenic-gpio-spi,id=lens-spi,clk=61,mosi=59,miso=60,cs=62,cs-high=on,mode=3 \
   -device ms419xx,id=lens,bus=lens-spi,cs=0,vd-pin=63,out-lead=on,range-ab=25664,range-cd=76864,pi-ab-pin=54,pi-ab-pos=14016,pi-ab-level=1,pi-cd-pin=51,pi-cd-pos=19776,pi-cd-level=1,lens=cam,lens-zoom=0,lens-focus=1
   qom-set /machine/peripheral/cam subject-distance 1500
   qom-get /machine/peripheral/cam focus

On a Vanhua Z55D that is its stock firmware's lens (zoom on AB, focus on CD,
``-global ingenic-gpio.in-pa=0xfffebdff`` as above), whose own autofocus
runs after the app's start-up calibration: after every zoom move, and when
the picture changes (a ``qom-set`` of the focus or the subject's distance),
it ended within two steps of the best focus in 23 of 25 runs (kicks of the
focus by up to 40 steps, a subject at 1 m, zooming from either side); a kick
of 60 at the tele stop, next to the lower stop, was not recovered (39 off),
nor was the zoom move after it (12 off). A guest's own search
reads the AF statistics (the T31's zone sums, ``IMP_ISP_Tuning_GetAfHist``)
and moves the focus motor: ``qom-get /machine/peripheral/lens steps-cd`` and
the ``focus`` of the sensor say where it is, and the best place, which
the zoom and ``subject-distance`` set, is the focus at which the statistics
peak. The best place for a far subject follows the zoom's place z in steps:
``8 + 528.6 * (1 - (z / 400) ^ 3.76)`` (a fit to what the stock firmware does;
invented as a lens, not measured), and a subject at d millimetres adds
``100 * f * f / (d - f)`` with f the focal length, ``2.8 + 9.2 * z / 400`` mm
(d - f at least f).

The lens blurs the picture the sensor sees, before a sensor's samples and
the ISP's demosaic: an ISP whose Bayer order only swaps red and blue keeps the
peak, one that puts the greens elsewhere than the sensor has them makes a
zipper on the coloured areas that no focus takes out, and the statistics
have no peak.

Lens correction
---------------

The T21's, T23's, T31's, T40's and T41's ISPs correct lens distortion along
each row (the HLDC, ``hw/misc/ingenic-isp-hldc.c``) once its bypass bit is
clear: bit 20 of 0x40 on the T40 and T41 (0x6c for the T40's second
pipeline), bit 18 of 0x0c on the T23 and T31, bit 13 of 0x0c on the T21. The
block is at 0x15000 (T40, T41; 0x15080 for the T40's second pipeline),
0x9000 (T23, T31) or 0x2200 (T21), ten settings at 0x04 to 0x28 (k1 and k2, zoom, norm,
centre, the luma's then the chroma's) that take effect at a frame start
once asked for: through 0x44 bit 0 (luma) and 1 (chroma), or on the T21,
which has no 0x44, bits 0 and 4 of 0x00.

What tx-isp does with it, read from the vendor drivers and the sensor IQ
files: every IQ file of the T21 (36 checked) and T23 (33) and all but one of
the T31's (sc4236) and T40's (sc223a) bypass it, and the T41's tx-isp leaves
it bypassed; the T23's and T40's libimp can program it
(``IMP_ISP_Tuning_SetHLDCAttr``), the T31's and T21's only the tuning file's
block. A T41NQ, a T31X and a T40N have been measured: the settings read the
active copy and a write shows once 0x44 asks and a frame starts (which
clears 0x44; the T31 reads both its bits back, the T40 and T41 bit 0), 0x00
keeps 0x00010001, the T40's second block resets as the T41's, and the T31's
state words (0x2c to 0x40) differ from the T41's. The T41NQ's masks, remap
and stall rule, the T21's and T23's registers, the T21's latch and the T40's
second pipeline taking its frame size from its channel 0 are assumed. ``ingenic-isp-hldc-test`` runs each part's block and frames
through the correction against a reference remap.
