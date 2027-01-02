# Ingenic helper scripts

Companion scripts for booting and driving the Ingenic T-series machine
types (`ingenic-t10` through `ingenic-t33`) provided by this QEMU fork.
Distributed alongside the `qemu-system-mipsel` binary in release tarballs;
also usable in-tree from the build directory. The Linux tarballs also carry
`qemu-system-aarch64` with the SigmaStar Infinity6C machines (`ssc377d`
and its siblings), described in
[docs/system/arm/sigmastar.rst](../../docs/system/arm/sigmastar.rst).

## Release binaries

The Linux binaries need glib, pixman and libslirp
(`libglib2.0-0 libpixman-1-0 libslirp0` on Debian and Ubuntu).
The Windows build carries the DLLs it needs next to the `.exe`.
Not every release has a macOS build: see "Building on macOS" in
[docs/devel/testing/ingenic.rst](../../docs/devel/testing/ingenic.rst).
The Linux and macOS ones also carry `qemu-system-riscv32`, which runs the
RISC-V cores of the T31, T23, T32, T33, T40, T41 and A1 (see
[Zeratul fast boot](../../docs/system/mips/ingenic-fast-boot.rst));
Windows cannot share its memory with them.

## Documentation

The machines are described in QEMU's own documentation, under `docs/` in the
source tree and in the release archives:

| Page | What it covers |
|---|---|
| [docs/system/mips/ingenic.rst](../../docs/system/mips/ingenic.rst) | The Ingenic machines: variants, booting, and the pages on flash, SD and eMMC, Ethernet, Wi-Fi, video, motors and the rest |
| [docs/system/arm/sigmastar.rst](../../docs/system/arm/sigmastar.rst) | The SigmaStar Infinity6C machines |
| [docs/devel/testing/ingenic.rst](../../docs/devel/testing/ingenic.rst) | Building, the tests, and the pin, PWM and ISP traces |

Per-machine memory maps and the state of every block (modelled,
register-accurate, register-less window, stub), generated from the model
by `devdoc.py`, are in [devices/](devices/index.md), with the boot paths
and how the models were checked in [devices/README.md](devices/README.md).
`devdoc.py --check` fails when the pages are stale; CI runs it. The
SigmaStar machines' pages are in [devices/sigmastar/](devices/sigmastar/index.md),
written and checked the same way by `sigmastar-devdoc.py`.

## Scripts

| Script           | Purpose |
|------------------|---------|
| `qemu-bsp.sh`    | Main launcher. Auto-detects machine type from `-V <variant>`, sets up SSH and other port forwards, Wi-Fi, console socket/TCP, USB storage. |
| `qemu-uboot.sh`  | Start QEMU, wait for U-Boot prompt, send commands, capture output. Useful for scripting flash provisioning. |
| `qemu_drive.py`  | Connect to a UART chardev (UNIX socket or TCP), feed commands from stdin, append output to a log file. Pairs with `qemu-bsp.sh -c` / `-T`. |
| `qemu-boot.exp`  | Expect-based wrapper: wait for U-Boot, interrupt autoboot. |
| `qemu-cmd.exp`   | Expect-based wrapper: send a single U-Boot command, capture response. |
| `isp-trace.py`   | Read the ISP and sensor trace events: each frame's changes, snapshots, diffs between two runs, waveforms, a live page. See "ISP trace" in [docs/devel/testing/ingenic.rst](../../docs/devel/testing/ingenic.rst). |

## Quick start

Boot a thingino firmware image on T31:

```bash
./qemu-bsp.sh -i thingino-cam.bin
ssh -p 2230 root@localhost   # password: root
```

Boot a different SoC family by selecting a variant — the machine type is
auto-detected from the `-V` prefix:

```bash
./qemu-bsp.sh -i thingino-t20.bin -V t20x      # ingenic-t20
./qemu-bsp.sh -i thingino-t21.bin -V t21n      # ingenic-t21
./qemu-bsp.sh -i thingino-t23.bin -V t23n      # ingenic-t23
./qemu-bsp.sh -i thingino-t30.bin -V t30x      # ingenic-t30
./qemu-bsp.sh -i thingino-t31.bin -V t31x      # ingenic-t31 (default)
./qemu-bsp.sh -i thingino-t10.bin -V t10l      # ingenic-t10
```

Run `./qemu-bsp.sh -h` for the full option list.

## Docker

`docker/Dockerfile` builds `qemu-system-mipsel`, `qemu-system-riscv32`
and the plugins from this tree, the way the releases are configured but
without the A1 decoder's FFmpeg. It lays them out as the release tarball
does, with `qemu-bsp.sh` as the entry point, so the container takes the
script's options:

```sh
docker build -f contrib/ingenic/docker/Dockerfile -t qemu-ingenic .
cp thingino-cam.bin /srv/cams/cam.bin          # a copy: QEMU writes to it
docker run --rm -it --init -v /srv/cams:/work -p 2230:2230 qemu-ingenic \
    -i /work/cam.bin -V t31x -L 0.0.0.0
```

The forwards listen on every address already, so `-p` publishes them
as they are. The console stays on stdio (`-it`) unless `-T` moves it
to a port on 127.0.0.1, which `-p` cannot reach: pass `-L 0.0.0.0`
with it, and publish that port on 127.0.0.1 only, as it is a root
shell. `-F HOSTPORT:GUESTPORT` adds forwards past SSH,
such as the web UI and RTSP, and `-W` puts the network on a Wi-Fi chip
for cameras without Ethernet (see [Wi-Fi](../../docs/system/mips/ingenic-wifi.rst)):

```sh
docker run -d --init --name cam -v /srv/cams:/work \
    -p 2230:2230 -p 8088:8088 -p 8554:8554 -p 127.0.0.1:3331:3331 \
    qemu-ingenic -i /work/cam.bin -V t41nq -L 0.0.0.0 -T 3331 \
    -F 8088:80 -F 8554:554 -W atbm6062s,bus=msc1,ssid=thingino,psk=thingino123 \
    -E "-device image-sensor,model=os04d10,bus=i2c0"
```

`docker/compose.yaml` runs that camera as a service. Chrome will not
open some ports (10080 among them), so pick the web UI's host port with
that in mind. The emulation is CPU-bound: a T41 encoding 1440p keeps
two to three host cores busy.

## Locating the QEMU binary

`qemu-bsp.sh` looks for `qemu-system-mipsel` in this order:

1. `$QEMU` environment variable
2. Same directory as the script (release tarball layout)
3. `../../build/qemu-system-mipsel` (in-tree dev layout)
4. `$PATH`

Set `QEMU=/some/other/path` to override.

## Useful environment overrides

```bash
QEMU=...      # path to qemu-system-mipsel
KERNEL=...    # path to uImage (required in linux mode)
UBOOT=...     # path to u-boot-spl ELF (required in uboot mode)
FLASH=...     # path to flash image (required in linux/uboot mode)
CMDLINE=...   # kernel command line (linux mode only; sensible default)
```

## Console scripting

```bash
# Expose UART1 as a UNIX socket and drive it from Python:
./qemu-bsp.sh -i fw.bin -c /tmp/qemu.sock &
echo "uname -a" | ./qemu_drive.py /tmp/qemu.sock

# Or as TCP for the /uart Claude skill:
./qemu-bsp.sh -i fw.bin -T 3331
```

## Sample firmwares

The Thingino project publishes firmware images for each supported camera
model: <https://github.com/themactep/thingino-firmware>
