..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _ingenic-a1:

Ingenic A1
==========

The blocks that only the A1 has, and the A1 as a guest.

A1 video decoder
----------------

The A1's VC8000D decoder (0x13100000, IRQ 42) is modelled the way the
vendor ``vdec.ko`` and ``libimp`` drive it: the kernel starts a command-buffer
sequencer (VCMD), ``libimp`` fills the buffers with register writes to the
decoder core, and a core's enable bit decodes one picture of the stream
ring it was given: every slice of the picture, written to the picture
address as NV12 in the coded size, the stream position left where the
next picture starts. H.264 and HEVC (8-bit 4:2:0) are decoded; the
other codecs, the MMU and the reference-frame compression are not
modelled (a job in another mode only completes).

libimp reads a channel's pictures from a post-processor unit, not from the
decoder's pictures. Two units (register words 0x140 and 0x156; libimp uses
the one a channel's number differs from) take a window of the decoded
picture, scale it to the channel's output size and write it as NV12 or
NV21 to their own buffers. Measured against a bench A1N running the same
libimp calls: at the source size the output is byte-identical to FFmpeg's
NV12; a downscale is a separable polyphase filter, 8 bits between the
passes, with the coefficient table libimp builds in RAM (the registers give
its base, the tap counts and the step), and 98 to 99.5 percent of its
bytes equal the hardware's on 100x56 to 500x280 outputs of 640x360 and
1080p streams, the rest off by one. An upscale is Catmull-Rom
horizontally and a smoothstep blend of two rows vertically, 99.7 to 100
percent of bytes equal to the hardware's from 1.09x to 3x. Both are fitted
to the bench's output, not read from documentation. A downscale whose
unit has no tap count or table (libimp's second channel, unit 0, as
sample-pip's 640x360 window of a 1080p stream programs it: ratio words in
the step register, nothing at 0x1b5-0x1bc) is a box filter in fixed point,
taken in columns of 64 source samples as the hardware does: every byte
equals an A1N's, at ratios from 1.001:1 to 80:1. The units' tiled, planar
and RGB outputs are logged as unimplemented. HEVC pictures are written at the job
that decodes them (the SPS libavcodec sees asks for no reordering).

The bitstream decoding is libavcodec's, linked only when QEMU is
configured with ``--enable-ingenic-vdec-avcodec`` (off by default; it needs
the libavcodec 61 and libavutil development files). Without it the
device answers the same protocol and completes every picture as mid-grey,
and logs once that decoding is not built in. With it, pictures are
bit-exact with FFmpeg's decoder on the same stream (checked on the
SDK's 640x360 Main-profile H.264 and Main HEVC streams, whose decode
order is display order: a stream with reordered pictures would come out
in decode order, as the hardware writes it). One decoder is kept per
stream ring, and QEMU refuses to migrate while one is open.

A job whose buffer holds no parameter sets, as a V4L2 stateless driver
(mainline's hantro driver with the VC8000D variant) gives it, with the
slices alone and the references named by address, takes another way.
The model writes a stream of its own for libavcodec: the parameter sets
from the job's registers (sizes, tools, QP, chroma offsets, scaling
lists, and for H.264 the table behind register 175), every slice header
read with the lengths and flags the registers give and written again for
them, and the slice data behind it as they are. The reference lists are
written out in full for each slice, the registers' initial list with the
slice's own list modification applied. A table per decoder, from the
address of each picture it made to its picture order count and frame
number, finds the decoder of a job by the references it names, so
interleaved streams and buffers that change from picture to picture work,
and a core reset or the clock gate does not empty it. A reference the
decoder does not have (after a system reset, a snapshot load, a picture
that was never decoded) is put in for H.264 as an I_PCM picture made from
the 4x4 tiles in guest memory (uncompressed references, register 3 bit 8;
grey when they are compressed); for HEVC it is left to libavcodec, which
makes a grey one, and the pictures after it differ from the core's until
the next IRAP. Temporal direct prediction (H.264) and temporal motion
vector prediction (HEVC) that take their vectors from such a picture give
a different picture and the log says so. Interlaced, monochrome and
high-bit-depth jobs, long-term references (taken as short-term ones) and
tiles with columns of different widths (taken as uniform) are not
modelled. A snapshot of a machine whose decoders were fed slices alone can
be taken: the decoders are not in it, and the next jobs find their
references in guest memory as above. Measured: the 288 pictures of 12
generated streams (7 H.264 with B pictures, weighted prediction and
scaling lists, 5 HEVC with temporal motion vectors, slices and scaling
lists) decoded one picture a job with the slices alone are byte for byte
the A1N's, also with a new buffer for each picture and two streams at
once. Not measured, assumed from mainline's driver: the bit order of the
long-term flags and the PCM and tile fields; the scaling lists' order in
the table is checked on symmetric lists only.

A job takes the time it does on an A1N, in guest time: 498 us for a
640x368 H.264 P picture, 4.1 ms for a 1080p H.265 one, more for a large
intra. The host mostly takes longer. It decodes on a thread of its own, and
past the job's time the guest's clock stands still until the picture is
there, so the guest runs slower than real time while it decodes: with the
SDK's 16 windows of 640x360 at 25 fps (400 pictures a second), at about half
speed on four 2.1 GHz host cores. The IPU's jobs hold the clock the same
way. ``-global ingenic-a1-vc8000d.silicon-time=off`` lets the guest's clock
run with the host's: the guest keeps real time and gets fewer pictures. A
full queue then takes the guest 100 ms, and libimp logs ``decode error! rv=-99`` and drops frames when a stream's next picture comes before its last
job is back.

The guest's own code runs at the host's speed. On a host whose CPUs are all
busy its vCPUs wait for one, and libimp's threads would come late by the
guest's clock. So while the decoder is in use the clock also leaves out what
the vCPUs waited for a host CPU (from ``/proc``, so on Linux hosts only): the
guest gets slower, not late. With eight busy loops on four CPUs the 16
windows run at a third of real time. On other hosts, or for a guest that
does not depend on the host's load at all, ``-icount shift=1,sleep=on`` makes
guest time follow the guest's instructions.

The release builds have it: they link a static libavcodec and libavutil
from FFmpeg 7.1.5, unmodified, with only the H.264 and HEVC decoders
(``.github/scripts/build-ffmpeg.sh``), so they need no FFmpeg installed.
FFmpeg is LGPL 2.1 or later; its source is
https://ffmpeg.org/releases/ffmpeg-7.1.5.tar.xz. The same script builds
it for a local static build: ``build-ffmpeg.sh $HOME/ffmpeg``, then
``PKG_CONFIG_PATH=$HOME/ffmpeg/lib/pkgconfig ../configure --enable-ingenic-vdec-avcodec ...``.

The identity is what a bench A1N reads after ``vdec.ko`` has initialised:
VCMD +0x00 is 0x43421200, so the driver takes the new command protocol,
in which the interrupt handler finds the finished buffer by the id the
sequencer leaves in +0x68 (a JMP sets it from its fourth word); +0x04 is
0x20200618 and +0x08 to +0x3c are the read-only capability words, the
core's ID is 0x80018000 with build id 0x1f87, and the cache channel's
version is 5. Before the driver's init an A1N reads 0 in +0x08 to +0x38,
+0x3c 0x00400000, +0x40 0x20, +0x4c 0x80008000 and +0x5c 0x00100000;
``vdec.ko`` neither reads nor writes the capability words or +0x3c, so the
model shows them from the first start of the sequencer (the last write of
the init), which is an assumption: the bench can say when they appear.

The sequencer ends a chain as an A1N does: at a JMP with no next buffer yet
it waits, with status (+0x44) bit 6 and +0x3c reading 0x00400073. ``vdec.ko``
fills that JMP in for the next job and raises the count at +0x60, and the
sequencer goes on: a JMP is taken only while +0x60 is above the buffers run
so far, +0x0c, which a start keeps. Raised with the JMP still not ready, that
is a command error (bit 3), as is a word 0. An END gives bit 0, a stop
through +0x40 adds bit 4, and all of these leave it idle with the start bit
clear. A JMP with its interrupt bit raises bit 6 as it is taken, unless the
sequencer waited at it. A STALL on the core waits for bit 8 of the core's
register 1, for ever if no job sets it; a stop in one takes effect at the
command after it. +0x64 bit 8 masks the core's own interrupt, which else
holds the line up. A line ``vcmd irq_status=0x..`` of ``vdec.ko`` tells of one of
the bits 0 to 5. Assumed: bit 1 for a bus error, and that a command after a
stopped stall, unless it is none, is not run and gives bit 4.

A libimp of the 1.5 series (a stock A1 NVR image's) runs a job in decoding
mode 0 for every channel it creates. Mode 0 is not modelled (the job only
completes); the stock libimp is not known to take it in a bare sample, where
it picks mode 0xf like the SDK's. The windows of such an image were wrong
before the post-processor existed because their buffers were never written.

Trace the jobs with ``-trace 'ingenic_a1_vc8000d_*'``: the command buffers,
each NAL unit the job walks, the job's stream and output addresses, and
a CRC of every picture written, luma and chroma, to compare with a host
decode (``ffmpeg -apply_cropping 0 -f rawvideo``).

A1 display
----------

The A1's HDMI transmitter (``ingenic-a1-hdmi``: the controller at 0x13380000
and its PHY at 0x10075000) has a monitor on it, as the SDK's ``vo.ko`` and
U-Boot's VO driver use it: the receiver sense and PLL lock they poll, the
DDC master that reads the EDID, the interrupt on a finished transfer, and
the HPD pin on PB31. The monitor's EDID is 256 bytes (a base block with the
preferred mode, and a CEA-861 block with an HDMI vendor block and the
SDK's modes), from ``xres`` and ``yres`` (1920 by 1080) or a file:
``-global ingenic-a1-hdmi.edid-file=monitor.bin``. Unplug and plug it with
``qom-set /machine/soc/hdmi connected false`` (or ``true``): the HPD pin
follows and the driver's hot-plug thread sees it. The transmitter itself
sees the monitor only with PB31 on its function 1, as on an A1N (``vo.ko`` has
the pin as a GPIO): PHY_STAT0 (+0xc010) bit 1. Its bits 7:4 are the
receiver senses, 0xf3 in all with the PHY locked and the pin on function 1.
+0x410 latches the PHY's events, and its lock and senses as it powers up.

The A1's video display engine (``ingenic-a1-vde``, 0x13300000, IRQ 20) runs
frames at the rate of the timing the driver programs (the standard modes'
totals; ``-global ingenic-a1-vde.refresh-hz=N`` sets it), with the frame
interrupts in an A1N's order (mixer done 150 us before the frame's end, bits
28 to 31 134 us before it, DSC done and the latch at it, bits 24 to 27 at
the first active line after it, none at half a frame). What its
mixer shows is a QEMU graphic console of its own, composed when the display
asks: from the bottom to the top the background, the V0 and V1 NV12 windows,
the G layer (``fb.ko``'s framebuffer, any of the 24 ARGB orders) and the M
layer (the mouse cursor). ``-display gtk`` or ``vnc``
shows it as the second console (the first is the BT output's), and the
monitor takes it by name:

::

   (qemu) screendump /tmp/a1.ppm vde

What an A1N does and a driver has to know, all measured on one and modelled:

-  While frames run, a write to a layer's or the mixer's register shows after
   the frame's end that finds its group's bit in TOP_SHADOW_SET0/1 set.
   TOP_LAYER_EN, MIXER_ENABLE and the windows' words read back what was
   latched: two changes by read, change and write in one frame lose the first.
-  The alpha of G and M is straight and inverted: 0 is opaque, 255 not there.
   0x202bc gives the two values of a one-bit alpha.
-  The colour key compares R, G, B and alpha under masks. The reset values are
   a key on black with alpha 0; off is keys of 255 and masks of 0.
-  V0 zooms a crop of its canvas (0x2000c) up to the screen with MIXER_ENABLE
   bit 8 and the driver's four-tap tables. Beyond 8 times on an axis the engine stands still: the
   latch never comes, the picture stays, and INTP1 bit 0 (underflow) rises at
   each frame's end. An A1N needs its power switched then; here a reset of the
   machine helps too.
-  M's address loses bits 2:0, and a negative position is off the screen.

The output scaler, the BCSH and sharpening stages and the test pattern are
not modelled.

The VDE, DSC, mixer and CSC sit behind CPM CLKGR0 bit 28 (gate_vde), shut
at power-on: while it is set the window reads 0 and takes no write, as on
an A1N. Open, +0x0 reads 0x20210731 and +0x4 0x11111111, and every register
resets to what an A1N reads (1080p sizes in TOP and V0, the read-only status
mirror at +0x800 to +0x84c, the mixer's background 0x00808000, the CSC's
BT.709 matrix, DSC's 2200 by 1125 timing) and keeps the bits it keeps
(V0 +0x80 0xffff0007, DMA +0x04 3, mixer +0x20004 0x17055557 and +0x20024
0xf1ffffff, the matrix 0x3fff3fff). TOP_LAYER_EN keeps nothing until
TOP_MODULE_EN is on. The HDMI status words (+0x400 to +0x414) and the PHY
read 0 with no monitor, and its mask and DDC words reset to the A1N's.
These were measured with the output not started.

The VGA output's DAC (``ingenic-a1-vdac``, 0x10076000) reads 0 and keeps no
write: that is what an A1N shows with the VO running (0x10076200 to
0x100762ff), though ``vo.ko`` writes there. The rest of the page is assumed
the same.

A1 media blocks
---------------

The A1's AIP at 0x13090000 is the T41's (``ingenic-aip``): the same T, F
and P units at +0x000, +0x200 and +0x300 with the registers of the SDK's
``aip-driver``, interrupts 40, 39 and 38 of the INTC (IRQ_AIP0 to
IRQ_AIP2), and the SDK's ``sample_aip`` runs on it. With the ``a1`` property
it reads as an A1N does: each unit's TIMEOUT (+0x0c) resets to 0xffffffff,
T's +0x10 to 0x00020002, T's CFG does not keep bit 10, a T step with no job
loaded leaves CTRL 0x9 and IQR 0x8, and F's TIMEOUT counts down 0xd4 cycles
over a job (only the 2x2 NV12 case is measured). Its IPU at 0x13080000
is not the T-series' ``ingenic-ipu``; see below.

Its JPEG engine at 0x13200000 is a HELIX, the T23's (``ingenic-a1-helix``; JPGC
+0x20 reads 0, +0x60 0x00110800, GLBC keeps all 32 bits, the EFE's +0x0c and
+0x18 to +0x30 read 0x13200000; the SCH words and JPGC +0x04 to +0x1c hold
junk on an A1N at power-on and read 0 here): the
vendor kernel's ``soc_vpu`` helix driver (scheduler at 0x84, units SCH,
VDMA, EFE, SDE, JPGC at their T-series offsets), interrupt 33 of the INTC,
reset through CPM SRBC0 bit 22 (the stop request, bit 21, is acknowledged
at once in bit 20). libimp's ``IMP_VENC`` JPEG channels run on it.

The A1's IPU
------------

The A1's 2D engine at 0x13080000 (INTC source 46) is the one the vendor
``ipu.ko`` and libimp's TDE drive, and it is not the T-series IPU. The
driver hands it a chain of descriptors in RAM at +0x14 and starts it with
+0x10; a descriptor is a header (the TDE operation, the length, the next
descriptor or 0xffffffff, two scaler tables) and register writes in
(count << 16 \| register) groups that fill the BK, FG, MK and OT surface
registers from 0x1040, and a write of 1 to 0x1010 runs the job. The chain's
end sets STATUS bit 0 and raises the interrupt; +0x24 and +0x1018 clear
the status bits, and a job the model does not run sets bit 2 of +0x1014.
A job takes the longer of 1.67 ns a pixel out and 1.11 ns a pixel in, of
virtual time. Surfaces are in bytes of stride; a negative FG stride goes up
from the address given, the last row's (libimp's overturn), OT bit 28 turns
each row round (mirror), OT bit 26 copies the bytes as they are, a constant
FG (bit 25, the colour in INFO3) fills, and the CLIP box keeps what it holds
or all but that. +0x5c counts the descriptors a chain has done. A chain that
loops never ends, as on the part, until +0x40; a job with a size over 4096
fails. libimp's copy, fill, resize, mirror, overturn and NV12 to ARGB jobs
give the CRCs measured on an A1N, and so does its blend (source over).

Scaling and conversion work on 8-bit A, R, G, B pixels (the chroma of the
NV12 types repeated over each block): the packed types 0 to 7 (RGB888,
RGB565, RGB555, RGB444, ARGB8888, ARGB8565, ARGB1555, ARGB4444) in the
channel orders 0 (ARGB), 5 (ABGR), 8 (RGBA) and 13 (BGRA), and NV12, NV21,
NV16 and NV61. The scaler is two passes of the 513-phase, eight-tap
tables libimp builds with a Lanczos curve (14-bit signed taps summing to
2048), first vertical with the descriptor's first table, then horizontal with
its second, each rounded to 8 bits. Output n lies at step \* n, with no half
pixel, the step being (source << 14) / destination; the phases above 256 are
those below turned round. The alpha of a conversion is FG's by INFO2 bits 9:8
(0 none, 1 the pixel's, 0 for a type that has none). The colour conversion is
the 3 x 3 matrix at +0x10d4 (14-bit, 10 fraction bits) on the three
channels, libimp's default BT.709 full range included.

The blend (OSD at +0x1108: the command and the two factor modes of the
TDE's blend options) takes FG over BK per channel with the factors of
the command (Porter-Duff on premultiplied colours: source over is FG + BK \*
(1 - FG's alpha), in 256ths with 255 for all, measured) or the two modes, the
alpha a surface's pixel alpha or, with INFO2 bits 9:8 of 2, the global alpha
in INFO2 bits 7:0. Writing 1 to +0x1020, which every descriptor does first,
puts the job registers back to their reset values: a clip box or a
conversion does not outlive its job.

The registers read what an A1N reads: the version 0x20210708 at +0x0 and
+0x1000, +0x80 0x00140120, +0x2c (the status mask) 3 at reset, and 640 by
480 (0x028001e0) in each surface's SIZE, with the kept bits measured on it
(+0x1050 0xc2ffffff, +0x10c8 0x80000001, +0x10d0 0xffff0003, +0x10d4
0x3fff3fff, +0x1108 0x80000fff, +0x1110 0x01011111, +0x1114 0x001fffff).
+0x40 puts the register file back to its reset values too and clears the
interrupt mask at +0x101c, but keeps +0x14 and +0x2c (measured on an A1N);
+0x1024 clears nothing. While CPM CLKGR0 bit 29 (gate_ipu, set at power-on)
is set every register reads 0 and takes no write, as an A1N's does under
U-Boot (measured). The status mask resets to 3, so a driver unmasks the interrupt
(vendor ``ipu.ko`` writes 0). IPUMCDR (CPM 0xbc) reads 0 at reset and stores
what the kernel's clock driver writes.

The A1 as a network and SMP guest
---------------------------------

The A1's XGMAC (0x130b0000, dwxgmac2) takes a received frame only while
the driver has the receive DMA running (RXST at 0x3108 and the MAC's RE at
0x0004, as ``dwxgmac2_dma_start_rx()`` sets them). stmmac stops it, frees the
ring and allocates a new one whenever it resets the adapter; a frame
written into the old ring lands in memory the guest has reused.

The transmit DMA is gated the same way (TXST at 0x3104) and restarts at the
head of the ring whenever the driver writes the ring's address (0x3114).
The model used to keep its position across that. U-Boot leaves the position
in its own ring, so Linux's first frames were read from there and never
sent: the queue timed out ("NETDEV WATCHDOG", "Reset adapter") every 12 s,
and each reset freed the ring and allocated another. The next kick of the
tail pointer then read the freed ring as descriptors: a kernel pointer in
its last word has bit 31 set, which counted as an owned descriptor, and
clearing OWN wrote the pointer back without bit 31. That is the oops seen
in about one stock NVR boot in eight, always right after "Reset adapter" (a
task's stack pointer 0x8aff2000 read as 0x0aff2000, a page-table page's
address, an rb-tree node), with ``-accel tcg,thread=single`` as well as
multi-threaded.

With the fix, 48 stock-image and 48 stress-image boots (a fork/thread/COW
loop) of 900 s each, half of them single-threaded and half multi-threaded,
on two aarch64 hosts with user networking, ended with no oops and no "Reset
adapter". The control with the old model (12 single-threaded stress boots
on one host, no networking) ended in 2 oopses and 10 watchdog reboots, with
1 to 60 "Reset adapter" lines each.

With ``-accel tcg,thread=single`` the stress image's app dies of its own
watchdog ("hand ... purpose_id=0x9000 Is Dead", ``dog_reboot``) about 12
minutes after power-on, in 24 of 24 boots, and the stock image in 1 of 24.
The multi-threaded default had none in 24 stress and 24 stock boots. The
cause is not found; the VC8000D is the same in both modes.

In the same runs a ``usb-mouse`` on the first USB bus was not enumerated by
the guest after U-Boot had used the port, so no pointer reaches the GUI;
the cause is not found.
