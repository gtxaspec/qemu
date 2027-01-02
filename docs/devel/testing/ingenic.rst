..
   SPDX-License-Identifier: GPL-2.0-or-later

.. _ingenic-testing:

Testing the Ingenic machines
============================

How to build and test the Ingenic machines, and the inputs, traces and
checks they have for it.

.. _ingenic-building-and-testing:

Building and testing
--------------------

To build what the Linux releases ship (the A1's video decoder model decodes
with a static FFmpeg's H.264 and HEVC decoders; without it the decoder's
jobs complete with a mid-grey picture):

.. code-block:: shell

   sh .github/scripts/build-ffmpeg.sh "$HOME/ffmpeg"
   mkdir build && cd build
   PKG_CONFIG_PATH="$HOME/ffmpeg/lib/pkgconfig" ../configure \
       --target-list=mipsel-softmmu,riscv32-softmmu,nds32-softmmu,aarch64-softmmu \
       --with-devices-aarch64=sigmastar --enable-slirp \
       --enable-ingenic-vdec-avcodec
   ninja qemu-system-mipsel qemu-system-riscv32 qemu-system-nds32 \
       qemu-system-aarch64

``--with-devices-aarch64=sigmastar`` builds the SigmaStar machines alone
into ``qemu-system-aarch64`` (``configs/devices/aarch64-softmmu/sigmastar.mak``)
rather than every ARM board; leave ``aarch64-softmmu`` out for the Ingenic
machines only.

.. _ingenic-building-on-macos:

Building on macOS
~~~~~~~~~~~~~~~~~

With Homebrew, and without the SigmaStar machines:

.. code-block:: shell

   brew install ninja pkg-config glib pixman libslirp dtc gmp
   sh .github/scripts/build-ffmpeg.sh "$HOME/ffmpeg"
   mkdir build && cd build
   PKG_CONFIG_PATH="$HOME/ffmpeg/lib/pkgconfig" ../configure \
       --target-list=mipsel-softmmu,riscv32-softmmu,nds32-softmmu \
       --disable-docs --disable-werror --enable-slirp \
       --enable-ingenic-vdec-avcodec
   ninja qemu-system-mipsel qemu-system-riscv32 qemu-system-nds32

Before a change goes in
~~~~~~~~~~~~~~~~~~~~~~~

-  ``JOBS=4 sh .github/scripts/run-qtests.sh build qtest-logs`` builds and
   runs every ``tests/qtest/ingenic-*-test`` against
   ``build/qemu-system-mipsel`` and every ``tests/qtest/sigmastar-*-test``
   against ``build/qemu-system-aarch64``, each under a 10 minute limit
   (``TIMEOUT``), with each test's log in ``qtest-logs/``. A test that fails
   among the others runs once more alone and is reported as a flake if it
   passes then. A family whose binary is not built is skipped, and the
   summary says so. A new ``ingenic-*-test.c`` or ``sigmastar-*-test.c``
   needs no edit to the script.
-  ``python3 contrib/ingenic/devdoc.py --check --qemu build/qemu-system-mipsel`` fails when the device pages are stale; without
   ``--check`` it writes them. ``python3 contrib/ingenic/sigmastar-devdoc.py --check --qemu build/qemu-system-aarch64`` does the same for the
   SigmaStar pages.
-  ``scripts/checkpatch.pl`` is clean on each commit, one change a commit
   under a ``subsystem: summary`` subject, as QEMU's
   :doc:`style </devel/style>` and
   :doc:`patch </devel/submitting-a-patch>` guides ask.
-  Function multiversioning (``target_clones``) needs an ifunc resolver,
   which the Windows build lacks: guard it with ``CONFIG_LINUX``.

CI (``.github/workflows/build-ingenic.yml``) builds for Linux x86_64 and
aarch64 and Windows (the SigmaStar machines for Linux only), runs
the Ingenic and SigmaStar qtests on both Linux builds and the
device-page checks on x86_64, and checks that the Linux binaries start
on Debian 12 and 13 and Ubuntu 24.04 and 26.04. It runs on an
``thingino-*`` tag, which also publishes the release, and on demand on any
branch, a fork's included:

.. code-block:: shell

   gh workflow run build-ingenic.yml --ref my-branch

One more job, ``wasm``, builds the WebAssembly emulator described below. It
gates nothing: no other job waits on it, its failure does not fail the
run, and what it uploads (``wasm64-qemu-system-mipsel``) is not a release
asset.

.. _ingenic-building-for-webassembly:

Building for WebAssembly
~~~~~~~~~~~~~~~~~~~~~~~~

The tree builds ``qemu-system-mipsel`` for WebAssembly (wasm64) with
Emscripten: QEMU's Emscripten host support, a few fixes to it, and a TCG
backend (``tcg/wasm64``, Kohei Tokunaga's series) that interprets a
translation block until it has run 6000 times and then compiles it to a
WebAssembly module of its own. It is the source of the browser build of
thingino images, https://github.com/thingino/qemu-web. The tree's
Emscripten container has the compiler and the static libraries the build
links (zlib, libffi, pixman, GMP, glib):

.. code-block:: shell

   docker build -t qemu-wasm64 \
       -f tests/docker/dockerfiles/emsdk-wasm64-cross.docker \
       tests/docker/dockerfiles
   mkdir build-wasm emcache
   docker run --rm --user "$(id -u):$(id -g)" \
       -e HOME=/tmp -e EM_CACHE=/emcache \
       -v "$PWD:/src" -v "$PWD/build-wasm:/build" \
       -v "$PWD/emcache:/emcache" -w /build qemu-wasm64 sh -ec '
           emconfigure /src/configure --cpu=wasm64 --static \
               --target-list=mipsel-softmmu \
               --disable-docs --disable-tools --disable-plugins \
               --disable-werror
           ninja qemu-system-mipsel.js'

That leaves ``qemu-system-mipsel.js`` and ``qemu-system-mipsel.wasm`` in
``build-wasm``. It has no user network (the container has no libslirp) and
no FFmpeg for the A1's decoder.

-  Node.js: 23 or newer for wasm64; 24 is what it is tried on.
   ``node scripts/run-emscripten.mjs build-wasm/qemu-system-mipsel.js -- -M ingenic-t31 ...`` runs it on a terminal, with the guest's files in a
   package made by Emscripten's ``file_packager.py`` (``--preload``). The
   monitor's ``quit`` does not end it: send the node process SIGINT.
-  A browser: one with 64-bit WebAssembly memory (memory64) and
   ``SharedArrayBuffer``, which the emulator's threads need, so the page has
   to be cross-origin isolated (``Cross-Origin-Opener-Policy: same-origin``,
   ``Cross-Origin-Embedder-Policy: require-corp``).
   ``--enable-wasm64-32bit-address-limit`` is the series' option for an
   engine without memory64; it is not tried here.
-  Input: nothing can wait on a file descriptor there (``qemu_poll_ns()``
   sleeps up to 1 ms and reports none ready), so the page or script hands
   a chardev its bytes itself: the chardev's id into ``qemu_wasm_chr_idbuf()``,
   the bytes into ``qemu_wasm_chr_inbuf()`` (both in the exported ``HEAPU8``),
   then ``qemu_wasm_chr_input(len)``, which queues them for a bottom half of
   the main loop and returns how many it queued (``chardev/char-wasm.c``).
-  The backend does not implement these TCG operations and leaves them to
   the generic expansions: deposit, unsigned extract and extract2, add and subtract with carry, not, andc, orc, eqv,
   nand and nor, the double-word multiplies and divides and the high
   halves of a multiply, the byte swaps, minimum and maximum, bit reversal,
   lea, and 128-bit guest loads and stores.

It is slow beside a native build: a thingino T31X image takes minutes to
reach its shell under Node.js, and longer in a browser.

.. _ingenic-test-inputs:

Test inputs
-----------

Buttons, card-detect switches and light sensors are inputs a test drives
from outside, through QOM properties of the SoC. ``in-pa`` to ``in-pf`` are
the levels outside drives onto each port's pads, one bit per pin, all
high (pulled up) until set; a pad set up as a GPIO output reads what it
drives. A switch that is closed from power-on, such as a button held
through the boot, is set with ``-global``, so U-Boot sees it too; a reset
keeps these levels, as it does not reach outside the chip:

.. code-block:: shell

   qemu-system-mipsel -M ingenic-t41 ... \
       -global ingenic-gpio.in-pb=0xf7ffffff         # PB27 low: a reset button held

A pad's internal pull does not show in what it reads unless the pad is
named in ``float-pa`` to ``float-pf``, the pads nothing outside holds: such a
pad reads 0 while its pull-down is on (a reset leaves some so) and high
otherwise, and ``in-pX`` or a device on the pad can still take it low. The
boards' own pull-up resistors are not modelled, which is why no pad floats
by default: a button or a card-detect pad would read pressed, or a card in.

.. code-block:: shell

       -global ingenic-gpio.float-pc=0x00007800      # PC11 to PC14 are free pads

While the guest runs, set them from the QEMU monitor; with the console on
stdio, put the monitor on a socket
(``-monitor unix:qemu.mon,server=on,wait=off``, or ``-E`` that to
``qemu-bsp.sh``) and reach it with ``socat - unix:qemu.mon``:

.. code-block:: shell

   (qemu) qom-set /machine/soc/gpio in-pb 0xefffffff   # PB28 low: press a button
   (qemu) qom-set /machine/soc/sadc aux0 300           # darken channel 0's photoresistor

``aux0`` to ``aux7`` are the 12-bit samples of the SADC's channels, 2025 by
default: a bright room to a photoresistor.

Silicon corpora
---------------

What the tests pin to silicon, so a model change that departs from a part
is a failing test on every build. None of it is a camera picture or vendor
code: inputs are generated in the test (xorshift noise or gradients), and
only what the part answered is kept, as a CRC32 or a register value.

.. list-table::
   :header-rows: 1

   * - Where
     - Part
     - What
     - Origin
   * - ``tests/qtest/ingenic-ldc-test.c``
     - T32LQ (T41's engine takes the same jobs)
     - CRC32 of the output of 640x360 LDC jobs: noise, and gradients of 16
       and 64 levels a pixel, with and without a 128 offset, for zoom alone,
       k1 alone and the vendor's table
     - the part's LDC run from user space over ``/dev/mem``, Nov 2026
   * - ``tests/qtest/ingenic-ldc-test.c``
     - T30X
     - CRC32 of two 1280x720 jobs
     - same method
   * - ``tests/qtest/ingenic-ldc-corpus-test.c``,
       ``ingenic-ldc-corpus-data.inc``
     - T30X
     - 40712 LDC jobs on a zeroed picture (registers and tables, as the
       change from the job before) and whether each ended or hung the part,
       and the CRC32 of the output of 50 noise-picture jobs
     - the part's LDC driven over ``/dev/mem`` with one-register sweeps and
       the vendor job, Nov 2026; written by
       ``contrib/ingenic/ldc-corpus.py``; the default run is a 1904-job
       subset, ``LDC_CORPUS_FULL=1`` runs all
   * - ``tests/qtest/ingenic-isp-stage-test.c``,
       ``ingenic-isp-stage-sweep.inc``
     - T32LQ
     - CRC32 of a window of the YDNS's and BCSH's output at 76 settings, on
       noise, cells and blocks of 2560x1440
     - NV12 put in behind the noise reducer by the part's raw RDMA, Dec 2026
   * - ``tests/qtest/ingenic-avpu-h264-test.c``,
       ``ingenic-avpu-h264-full.inc``
     - T31X
     - CRC32 of the whole slice data of 31 I pictures of 640x352, Main and
       High, QP 22 to 42: patterns, noise, stripes and flat grey, with the
       part's macroblock kinds
     - generated pictures put into the vendor library's encode jobs, Oct 2026
   * - ``tests/qtest/ingenic-avpu-jpeg-test.c``
     - T40XP
     - CRC32 of 13 JPEG files up to 1920x1088, with restart intervals,
       strides wider than the picture and sizes that end within an MCU
     - the part's JPEG core run through its driver, Dec 2026
   * - ``tests/qtest/ingenic-census-test.c``, ``ingenic-census-regs.inc``
     - T10L, T20X, T21N, T23N, T23DL, T30X, T31X, T32LQ, T40N, T40XP, T41NQ,
       T41LQ, A1N
     - about 3000 peripheral registers (address, value): AES, AIC, DES, DMIC,
       DRAWBOX, DTRNG, GPIO, HASH, I2C, I2D, INTC, IVDC, the T40's and T41's
       core OSTs, GMAC, MSC, PDMA, SADC, SFC, SSI, TCU, UART and the A1's,
       T32's and T41's ASDMIC
     - each part's registers read at the U-Boot prompt (reads only, no side
       effects), Oct to Nov 2026, kept where the model at reset read the
       same, twice

The census table holds the registers on which the silicon and the model
agreed when the census ran. A register the firmware had programmed before
the read, and that the model leaves at its reset value, is not there; the
CPM has its own test, the RTC counts, and the eFuse differs per chip, so
those blocks are left out. A block the model stubs as zeroes appears where
the silicon read zero too, and the test cannot tell the two apart. The
other tests of this directory that check CRC32s, ramps and register values
against a part (JPEG, IPU, I2D, HLDC, CPM, UART and the others) name their
origin in their own headers.

Left out: the T32's k2-alone jobs, whose top rows (and a few others) the
part fills from its line buffer's earlier contents, and the out-of-range-zoom
job but for its first columns, where a few rows of the next column differ;
the lens-correction (HLDC) captures and the ISP statistics
captures, which are sensor pictures of a scene.

The stock firmware and vendor library dumps stay out of the tree as well:
they are vendor code, and this is a public repository. No qtest and no CI
job reads them, so a build without them runs every test. What depends on
them:

-  Values the tests and models carry, taken from a dump: what libimp
   programs (its quality 75 JPEG quantizers, the IPU's conversions, the
   settings it leaves a T23N's or T31's ISP streaming with, the headers it
   writes round an encoder's stream) and the replies of Wyze's MCU firmware
   02.01.09. A test names the source in its header. The test keeps the
   value, so it runs without the dump; a change to such a value is checked
   against the dump by hand.
-  ``contrib/ingenic/wco2-sleep-e2e.py``, which runs the sleep and wake cycle
   on a stock Wyze Cam Outdoor v2 image.
-  A stock image booted to its app, the check a change to a model is tried
   on before it goes in (a Jooan T31LC streaming, a T33L's detector on the
   TNPU, the A1's watchdog runs), and an ISP trace of a stock driver to
   diff against another.

Some rules rest on captures of a camera's view, which stay private too, and
their qtests compare the model with a second implementation of the rule, not
with a part's bytes. A change to one of these passes if the test is changed
along with it, so check it against a new capture:

.. list-table::
   :header-rows: 1

   * - Rule
     - Measured on
     - Test
   * - The lens correction's (HLDC) remap and what stops it
     - T41NQ
     - ``ingenic-t41-hldc-test.c``, ``ingenic-isp-hldc-test.c``
   * - The noise reducer's (MDNS) weights, limits and motion gate, and the
       T31's smoothing and sharpening
     - T23N, T31, T32LQ, T40XP, T41LQ
     - ``ingenic-isp-mdns-test.c``
   * - The layouts, tags and counts of the AE, AWB, AF, ADR, defog, TMO, LCE
       and WDR statistics
     - T20X, T21N, T31X, T32LQ, T41NQ
     - ``ingenic-isp-stats-test.c``

They are kept outside the repository and its releases. Read your own from
the camera's flash (with a programmer, or the ``mtd`` partitions from a shell
on the camera), and boot a copy: the guest's flash writes go to the image.
Then:

.. code-block:: shell

   ./qemu-bsp.sh -i stock.bin -V <variant>       # boot to the app, console on stdio
   contrib/ingenic/wco2-sleep-e2e.py wco2.bin --wdt-scale 10
   contrib/ingenic/isp-trace.py diff stock.log open.log --at stream

.. _ingenic-pin-trace:

Pin trace
---------

``-global ingenic-gpio.trace=<chardev>`` logs every pin whose function or
level changes, one JSON line each:

.. code-block:: shell

   qemu-system-mipsel -M ingenic-t31 ... \
       -chardev file,id=gpiotrace,path=gpio.jsonl -global ingenic-gpio.trace=gpiotrace

.. code-block:: json

   {"t":0,"reset":true,"ports":3}
   {"t":488804570,"pin":"PA23","gpio":23,"fn":"func","func":1,"pc":"0x87fac260"}
   {"t":11904180350,"pin":"PA18","gpio":18,"fn":"out","lvl":1,"pc":"0x80017874"}
   {"t":80215212363,"pin":"PB28","gpio":60,"fn":"irq","trig":"low","mask":0,"lvl":0,"src":"ext"}

``t`` is QEMU's virtual time in ns. ``fn`` is what the pin now is: ``func``, a
device function (``func`` 0 to 3); ``out`` or ``in`` with its level; or ``irq``
with its trigger (``low``, ``high``, ``falling`` or ``rising``), ``mask`` and
level. ``pc`` is the guest PC that made the change, as of the start of its
translation block; ``"src":"ext"`` marks a level driven from outside, by a
test input or a device on the wire. A reset writes the ``reset`` line, and
a pin keeps its reset state until it is logged.

PWM trace
---------

The timer unit's channels and the PWM block's (T32, T33, T41, A1) compute
the level each would drive at its pad, as a T31X, T40XP, T41NQ and T32LQ
drive theirs at U-Boot. Each channel's output reads as QOM properties,
``pwmN-level``, ``pwmN-period-ns`` and ``pwmN-high-ns`` (0 while the level
holds), under ``/machine/soc/tcu`` and ``/machine/soc/pwm``, and with ``trace``
set to a chardev each change is a JSON line. A pad in its PWM function
reads the channel's level; in any other function it reads what outside
holds on it. On the T21, PWM6 is PC15's function 1, as a T21N has it, not
function 0, where the data sheet lists it (``ingenic-pwm-pad-test``):

.. code-block:: shell

   qemu-system-mipsel -M ingenic-t41 ... \
       -chardev file,id=tcutrace,path=tcu.jsonl -global ingenic-tcu.trace=tcutrace \
       -chardev file,id=pwmtrace,path=pwm.jsonl -global ingenic-pwm.trace=pwmtrace

.. code-block:: json

   {"t":0,"reset":true,"channels":16}
   {"t":48224695078,"pwm":0,"lvl":0,"period":3799188,"high":1424695,"edge":2372209,"pc":"0x55ecd7c0"}
   {"t":49269497394,"pwm":0,"lvl":0,"period":3799188,"high":2374492,"edge":1396908,"src":"hw"}
   {"t":50291474965,"pwm":0,"lvl":1,"src":"hw"}

``lvl`` is the level now; while the output toggles, ``period`` and ``high`` are
its period and high time in ns and ``edge`` the ns until its level next
changes, so a line describes every edge until the next line for that
channel (``"tcu":N`` for the timer unit's). ``pc`` is the guest PC behind the
change, ``"src":"hw"`` a change the block makes itself, as a stop at the end
of a period or a ``PWMUPDATE`` taking effect.

``pin-trace.py`` reads the GPIO, timer unit and PWM traces together:

.. code-block:: shell

   contrib/ingenic/pin-trace.py log gpio.jsonl pwm.jsonl
   contrib/ingenic/pin-trace.py vcd gpio.jsonl pwm.jsonl -o pins.vcd
   contrib/ingenic/pin-trace.py serve gpio.jsonl pwm.jsonl

``log`` prints each change in time order, ``vcd`` the pins and every PWM edge
as waveforms (a pin in a device function as ``z``), beside each channel's
share of time high as a real signal, and ``serve`` a live page of the PWM
outputs' frequency and duty and the pins' state, following the files as
they grow.

.. _ingenic-isp-trace:

ISP trace
---------

The ISP models' trace events show what a driver programs and what the
hardware does with it, for the stock tx-isp and any other driver alike:

-  ``ingenic_isp_*``, the T21's, T23's, T31's, T32's, T33's, T32 Pro's,
   T40's and T41's ISP and the T30's multi-scaler: ``_read`` and ``_write``,
   each register access with the guest PC behind it (as of the start of
   its translation block) and the register's name where the model knows
   it (``ch1.y_push``, ``p1.int_sta`` for pipeline 1, ``vic0.ctrl``, ``ae+0x2c``,
   ``osd.pic0.3+0x4``); ``_shadow``, each (value, offset) pair through the
   shadow port as the register it lands in; ``_rcfg`` and ``_rcfg_write``, the
   register lists a T33's or T32 Pro's core loads and what they write;
   ``_frame``, ``_vic`` and ``_vic_wait``, frames as they start, VICs starting
   and stopping and why one takes no frame (its sensor in standby or
   without its clock, the CSI receiver held in reset, no sensor);
   ``_raise``, ``_irq`` and ``_vic_irq``, the status bits the hardware sets and
   the interrupt lines; ``_chan_push``, ``_chan_done``, ``_chan_drop``,
   ``_chan_pop``, ``_chan_clear`` and ``_ivdc``, channel buffers queued, filled
   or dropped (and why), read back and cleared, and frames over IVDC;
   ``_clock``, ``_reset``, ``_csi``, ``_mclk`` and ``_switch``, the ISP's clock gate
   and soft reset, the CSI receiver's reset, the sensor's clock and a MIPI
   switch
-  ``ingenic_t20_isp_*``, the T10's, T20's and T30's Apical ISP: ``_read``
   and ``_write`` (the VIC, the glue's ``top.*``, the core's interrupt slots
   and ports and its writers by name), ``_vic``, ``_frame`` (a frame's start
   and, half a frame later, its output), ``_event`` (an Apical event and the
   interrupt slots it latches in), ``_writer`` (a video DMA writer moving to
   its next bank) and ``_irq``; ``ingenic_t30_ncu_write`` the T30's noise
   reducer
-  ``image_sensor_*``: ``_write`` and ``_read``, each register by its address (a
   banked part's as page << 8 \| register), ``_stream``, frames on or off,
   and ``_exposure``, the integration time and gain as they change, on the
   parts whose exposure registers are known
-  ``ingenic_ldc_read`` and ``ingenic_ldc_write``: each access to the LDC
   engine (the T30's, the T32's and T33's, the T41's), with the model's
   name, the offset and the value

The model applies a shadow write at once: when silicon latches one, at
frame start or a sync, is not modelled. Reads are most of a log (the
Apical firmware polls): ``-trace '-ingenic_isp_read'`` after the pattern
leaves them out.

``isp-trace.py`` reads such a log:

.. code-block:: shell

   qemu-system-mipsel -M ingenic-t31 ... -device image-sensor,model=gc2053,bus=i2c0 \
       -msg timestamp=on -trace 'ingenic_isp_*' -trace 'image_sensor_*' -D isp.log
   contrib/ingenic/isp-trace.py log isp.log
   contrib/ingenic/isp-trace.py snapshot isp.log --at frame:30
   contrib/ingenic/isp-trace.py diff stock.log other.log --at stream
   contrib/ingenic/isp-trace.py vcd isp.log -o isp.vcd
   contrib/ingenic/isp-trace.py serve isp.log

A register's state there is what was last written to it, by the driver,
through the shadow port or by a register list. ``log`` prints each frame's
events as they come and then every register the frame left changed, from
its value before the frame to its last (``--writes`` every write, ``--pc``
the PC behind it, ``--irq``, ``--channels`` and ``--reads`` more). ``snapshot``
gives each register's value at a point, ``stream`` (as a VIC starts),
``frame:N`` (as VIC 0's frame N starts) or ``end``, and how and in which
frame it got there. ``diff`` compares two logs' snapshots at the same
point, as a stock driver against another for the same camera would be:
the values that differ say what one sets and the other does not, rather
than in what order. Both leave out the registers that hold no state
(status, clears, FIFO pushes, ports) unless ``--all``; ``diff --no-addresses`` leaves out buffer addresses, which differ between any two
runs, and ``--ignore`` whatever else matches. ``vcd`` writes the registers that change as waveforms, beside the
frame counts and the sensor's exposure and gain. ``serve`` shows the
registers on a live page as the log grows: those changed this frame and
recently highlighted, the events and the exposure. With ``/proc/modules``
and a module's symbols, a PC names the driver function behind a write.

Cache coherency checker
-----------------------

The XBurst L1 caches are write-back and do not snoop DMA, so a missing
cache flush or invalidate works in QEMU and fails on a board. The
``coherency`` plugin follows every L1 line and reports where the guest
relies on coherence the silicon lacks:

.. code-block:: shell

   qemu-system-mipsel ... -plugin plugins/libcoherency.so,ram=128M,l1=32K \
       -d plugin -D coherency.log

``ram`` is the guest RAM size, ``l1`` the size of each L1: 16K on the T21 and
T23, 32K on the others. A report marked ``latent`` concerns a line that an
LRU model of the cache had already evicted, so the board most likely got
away with it. The report kinds are described at the top of
``contrib/plugins/coherency.c``. Boots take about 2.5x longer.
