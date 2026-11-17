# Using QNX 8.0 — a working guide for the claw-nx home lab

This guide is the practical layer between the [QNX codelabs](https://qnx.github.io/codelabs/) and this
repository. It covers what QNX actually is when you sit down at it, how to get a target you can log
into, how to install and build software on it, how to reach hardware from it, and how to make it talk
to the rest of the home lab. It is written for the claw-nx job: reading sensors, coordinating devices,
and passing events to OpenClaw.

Two things shape the tone:

- **QNX is not Linux, and it is thin in model training data.** Agents and humans both fall back on
  Linux assumptions — `apt`, `systemd`, `/etc/init.d`, `/dev` populated by the kernel, `gcc`, glibc.
  Almost none of that holds. Every non-obvious claim below should be checked on the target with the
  introspection commands in [Verify, don't assume](#verify-dont-assume) before it goes into code.
- **The codelabs are the source of truth for procedure.** Where a step here is compressed, the codelab
  is linked. Where the repo differs from the codelabs (this repo runs QNX in a container), the repo
  wins for this machine.

Contents: [mental model](#1-the-mental-model) · [get a target](#2-get-a-target-you-can-log-into) ·
[first hour](#3-the-first-hour-on-a-new-target) · [packages](#4-packages-the-only-package-manager-is-apk) ·
[building](#5-building-three-routes) · [porting](#6-porting-software-the-aports-way) ·
[hardware](#7-hardware-drivers-are-processes) · [images and boot](#8-images-and-boot) ·
[graphics and AI](#9-graphics-ai-and-the-desktop-stack) · [agents](#10-driving-qnx-with-a-coding-agent) ·
[claw-nx mapping](#11-what-this-means-for-claw-nx) · [cheat sheet](#12-command-cheat-sheet) ·
[failures](#13-failure-modes-worth-memorising) · [where to look](#14-where-to-look-things-up)

---

## 1. The mental model

QNX 8.0 is a microkernel RTOS with a POSIX personality. The kernel (`procnto-smp-instr`) does
scheduling, message passing, and not much else. Everything else — filesystems, networking, device
drivers, the display server, even `/dev` entries — is a **user-space process** you can start, stop,
inspect, and crash independently.

| Thing you expect from Linux | What QNX does instead |
| --- | --- |
| Kernel owns drivers | Drivers are processes: `devb-*`, `io-*`, `drm-*`, `screen` |
| `/dev` nodes are kernel objects | A resource manager publishes `/dev/...` paths in a namespace |
| `systemd` / `init` + unit files | An IFS boot image runs startup scripts; a minimal image may have no init at all until you write one |
| `/proc` is kernel state | `/proc/boot` is the boot image contents; `pidin` is the process inspector |
| `apt` / `dnf` | `apk` (Alpine's apk-tools, ported) |
| `gcc` + glibc | `qcc` + QNX libc, or clang from the self-hosted image |
| `gdb` everywhere, `strace` | `pidin`, `slog2info`, `use -i`, `on -d`, plus the Momentics/GDB path |
| `syslog` | `slog2` (structured, per-buffer) |
| `ip`/`ss` | `ifconfig`, `io-sock`, `netstat` |
| Shell is bash/dash | `ksh`-ish `/bin/sh` with real quirks (see below) |

Practical consequences that bite in a home lab:

- **Start order is explicit and matters.** Pipes, message queues, and `/tmp` are servers here, not
  kernel features. Start `pipe` before anything that needs `sudo` or `dbus`. Start input devices
  before the display server, and the display server before the compositor. The
  [Epiphany codelab](https://qnx.github.io/codelabs/epiphany-standalone-qnx/) is the clearest worked
  example: a hand-written `/bin/init` that starts each layer in order and prints an `INIT` line per
  stage. When something "just doesn't work" on a minimal image, that ordering is the usual cause.
- **`/proc/boot` is the boot filesystem**, and on the quick-start images several libraries and servers
  live there rather than `/lib` or `/sbin`. This is why the NVMe codelab has to set
  `PCI_CAP_MODULE_DIR=/proc/boot`.
- **The shell is not bash.** A documented trap from the QNX codelabs: with `set -u`, expanding an
  empty `"$@"` fails with `@: parameter not set`. Guard with `[ $# -gt 0 ]`.
- **Default credentials on QSTI are `qnxuser` / `qnxuser`**, and `sudo` takes the same password
  `qnxuser`. Change them on anything that stays plugged in.

---

## 2. Get a target you can log into

There are three usable shapes. Pick by what you are doing, not by what sounds most production-like.

### 2.1 QEMU quick-start image in this repo (x86_64, no hardware)

This is the path set up on `deba`, and it exists so QNX work does not need a Pi on the desk. The
container is Ubuntu 24.04 with QEMU 8.2, so the QNX Software Center and QEMU match the
[QSTI-on-Ubuntu codelab](https://qnx.github.io/codelabs/setup-qsti-qemu-on-ubuntu/). Host notes live
in `qnx/qemu/` and in the local-only `docs/plan/qnx-qemu-host.md`.

```bash
cd qnx/qemu
./qnx doctor          # kvm, virbr0, bridge.conf, bridge-helper, qemu
./qnx install         # runs incoming/qnx-setup-*.run, installs SDP into /root/qnx800
./qnx boot            # sources qnxsdp-env.sh, unpacks the image, runs mkqnximage --run
```

What is true about this setup:

- The bridge is `virbr0` at `192.168.122.1/24`, created by the container entrypoint because that is the
  name `mkqnximage` expects. QEMU guests get DHCP from `dnsmasq` in `192.168.122.10-250`.
- The guest defaults to 8 vCPU and 4 GiB, 720p, no Vulkan. `./qnx boot --headless` passes `-h`.
- The serial console is the launching terminal. Leave with `Ctrl-A` then `x`, or `mkqnximage --stop`
  from another shell in that directory. Guest IP: `ifconfig` on the serial console.
- Exit codes matter: `./qnx doctor` returning non-zero means fix the named line before booting.

Software Center is a GTK app inside the container on `DISPLAY`, and the SDP install is a GUI flow: install
`com.qnx.qnx800`, then the quick-start image package `com.qnx.qnx800.quickstart.qemu`. The second one is
what creates `~/qnx800/images/qemu`; without it `./qnx boot` correctly refuses with a message telling you
to install it.

### 2.2 Raspberry Pi 5 quick-start image (aarch64, real GPIO/camera)

```text
license  →  Software Center  →  install com.qnx.qnx800.quickstart.rpi5
         →  write image to SD with Raspberry Pi Imager  →  boot
```

Licensing is free for non-commercial use and takes minutes:
[myQNX account](https://www.qnx.com/account/login.html) → request at
<https://www.qnx.com/getqnx> → accept and deploy the license in the myQNX License Manager → install
Software Center. Do not hold a commercial and a non-commercial license active on one account; the
[license codelab](https://qnx.github.io/codelabs/get-non-commercial-qnx-license/) calls this out as a
legal and library-availability problem.

Image version is not cosmetic on the Pi. The camera codelabs require **QNX 8.0.5** QSTI
(`com.qnx.qnx800.quickstart.rpi5/0.5.0...`) and explicitly say 8.0.4 images are incompatible. Check with:

```bash
sudo use -i /proc/boot/procnto-smp-instr | grep TAGID    # expect e.g. QNXOS_805-XXX
```

### 2.3 Cross-compile only (no target booted)

Legitimate for CI and for existing build systems, but you cannot validate device behavior. The
[apk sysroot codelab](https://qnx.github.io/codelabs/apk-based-cross-compile/) makes this far less
painful than it used to be — see [§5.2](#52-cross-compile-with-qcc-and-an-apk-sysroot).

---

## 3. The first hour on a new target

Run these before trusting anything, including this guide.

```bash
uname -a                                   # QNX 8.0.x, arch, node name
cat /etc/apk/repositories                  # which repos this image actually has
sudo use -i /proc/boot/procnto-smp-instr   # TAGID = exact OS build
pidin ar | head -30                        # what is actually running
df -h                                      # ifs on /, plus data partitions
ifconfig                                   # is there an address at all
```

Then, for anything you plan to depend on, prove it exists rather than assuming:

```bash
apk search <pkg>            # is it packaged
apk info -e <pkg>           # is it installed (exit code)
command -v <tool>           # is it on PATH
use -i <binary>             # what is this binary, what's its usage
pkg-config --list-all       # what can a build actually link against
```

`pidin` is the workhorse. `pidin ar` shows pid, name, and arguments — which is how you learn that
`sensor` was started with `-c /etc/config/sensor/sensor_rpi5.conf`, or that `i2c-dwc-rpi5` is bound to
a given base address. `pidin -p <name> lib` shows the shared objects a process actually mapped, which
is how you catch a `/proc/boot` vs `/lib` mismatch.

Logs:

```bash
slog2info                       # everything
sudo slog2info -b sensor_service   # one buffer
slog2info -w                    # follow
```

---

## 4. Packages: the only package manager is apk

`apk` here is Alpine's apk-tools, ported. Repositories are on `repo.oss.qnx.com` (e.g.
`https://repo.oss.qnx.com/8.0.3/core`, `.../extra`, plus version-specific `qnx-extra`), and images come
preconfigured. Rules of thumb:

- **QNX-specific packages are prefixed `qnx-`**: `qnx-screen`, `qnx-sensor-framework`,
  `qnx-sensor-framework-dev`, `qnx-crypto-openssl3`, `qnx-vulkan`.
- **Python packages use `python3-` in QNX aports**, where Alpine uses `py3-`. This is the single most
  common porting mistake.
- `apk add` without `-dev` gives runtime; `-dev` gives headers, `.so` symlinks, and pkg-config files.
- `--allow-untrusted` is for a locally built `.apk` you have not signed into the target's key set.
- `--no-scripts` is for **sysroots on a non-QNX host**: package scripts assume a QNX runtime and will
  fail under Linux.

```bash
sudo apk update
apk search llama.cpp
sudo apk add mediapipe python3-pip curl sdl2-compat
sudo apk add --allow-untrusted ~/packages/extra/x86_64/gtk4-0.0.0-r0.apk
```

Grouped installs used in the codelabs, as a sense of what a capability costs:

| Capability | Packages |
| --- | --- |
| Camera + display on Pi 5 | `qnx-sensor-framework`, `qnx-sensor-framework-utils`, `qnx-sf-camera-imx708`, `qnx-sf-platform-broadcom-rpi5`, `qnx-screen`, `qnx-egl`, `qnx-gles`, `qnx-multimedia-framework`, `libturbojpeg`, `yaml` |
| Screen + Weston browser | `epiphany`, `font-dejavu`, `weston`, `weston-backend-qnx-screen`, `weston-shell-desktop`, `qnx-screen-virtio`, `qnx-hid`, `qnx-devh`, `qnx-devh-vmmouse`, `dbus`, `lz4-libs` |
| TFLite inference | `tflite-runtime`, `python3-tflite-runtime`, `python3-numpy`, `python3-pillow` |
| llama.cpp CPU | `llama.cpp`, `llama.cpp-libs`, `llama.cpp-extras` |
| llama.cpp Vulkan | above + `llama.cpp-vulkan`, `spirv-headers`, `spirv-tools`, `glslang`, `shaderc` |
| MediaPipe Python | `mediapipe`, `sdl2-compat` + `pip install PySDL2==0.9.17 --break-system-packages` |
| Native porting | `abuild` environment, `bazel6`/`cmake`/`ninja`/`clang` as needed |

Note `font-dejavu`. Without fonts, WebKit renders a blank white page with **no error** — indistinguishable
from a crash. That class of silent-missing-runtime-dependency is why [§6](#6-porting-software-the-aports-way)
ends with a `readelf` check.

---

## 5. Building: three routes

### 5.1 Native on the target (default for porting)

The QNX Developer Desktop image is self-hosted: `clang`, `clang++`, `python3`, `make`, `ninja`,
`cmake`, `git`, `abuild`. This is the route the
[agent-skills codelab](https://qnx.github.io/codelabs/qnx-agent-skills/) and the
[porting codelab](https://qnx.github.io/codelabs/porting-alpine-package-qnx/) use, and the route to
prefer for anything you will run on that target.

```bash
clang -o hello hello.c && ./hello
```

`qcc` also exists and is the supported compiler for safety-certified work and deep QNX debugging
integration. Trade-off, stated plainly by the cross-compile codelab: clang gives you newer C++ and
LLVM-based languages (Rust, Zig); qcc gives you the "native citizen" path for safety requirements.

### 5.2 Cross-compile with qcc and an apk sysroot

The trick that makes this bearable: turn the open-source ports into an apk-managed sysroot, then point
`qcc` at it. Full walkthrough in the
[cross-compile codelab](https://qnx.github.io/codelabs/apk-based-cross-compile/); the shape is:

```bash
# one-time: static apk-tools, abuild, own signing key, qsc-apk wrappers for SDP packages
mkdir -p ./qnx-apk-sysroot && cd ./qnx-apk-sysroot
mkdir -p usr/lib usr/bin && ln -s usr/lib usr/bin .
ln -s . x86_64                     # or aarch64le
apk --root . add --initdb --usermode
mkdir -p etc/apk/keys
curl -L -o etc/apk/keys/qnxosd.rsa.pub https://repo.oss.qnx.com/keys/qnxosd.rsa.pub
cp ~/.abuild/*.pub etc/apk/keys/
# etc/apk/repositories: repo.oss.qnx.com/{8.0.3,8.0.4}/{core,extra,qnx-extra} + local qsc-apk dirs
apk --root . update
apk --root . add --no-scripts qnx-microkernel qnx-microkernel-dev qnx-gcc-libs qnx-gcc
```

Then a Makefile carries exactly four pieces of knowledge:

```make
CC = qcc
SYSROOT ?= ../qnx-apk-sysroot
CFLAGS  += -I$(SYSROOT)/usr/include
LDFLAGS += -L$(SYSROOT)/usr/lib
export QNX_TARGET = $(SYSROOT)
export PKG_CONFIG_LIBDIR   := $(SYSROOT)/lib/pkgconfig:$(PKG_CONFIG_LIBDIR)
export PKG_CONFIG_SYSROOT_DIR := $(SYSROOT)
```

Verify the artifact before shipping it:

```bash
file hello-qnx     # interpreter must be /usr/lib/ldqnx-64.so.2
scp hello-qnx qnxuser@<target>:~/
```

Same four ideas (`QNX_TARGET`, `PKG_CONFIG_LIBDIR`, `PKG_CONFIG_SYSROOT_DIR`, include/lib paths) apply
to Meson, CMake, and Bazel. The codelab proves it by cross-compiling GTK4 and then OpenJDK 25.

With clang instead of qcc, `--sysroot=$(SYSROOT)` replaces the `-I`/`-L` pairs, and you still need
`-fuse-ld=$(which ntox86_64-ld)` because lld is not shipped.

### 5.3 Cross-compile existing CMake/autotools projects

Autotools projects hit two walls on QNX (`x86pc` build triple detection, and `libtool -fPIC` shared
linking). The Maelstrom codelab shows the working incantation for an SDL2 project:

```bash
CC=clang CXX=clang++ \
CFLAGS="$CFLAGS -Wno-reserved-user-defined-literal -Wno-register -Wno-implicit-function-declaration" \
LDFLAGS="-L/usr/lib -lSDL2 -lm -liconv -lscreen -lEGL -lsocket" \
./configure --with-sdl-prefix=/usr --prefix=/usr --disable-sdltest
```

Note what is QNX-specific in that line: `-lscreen -lEGL -lsocket -liconv`. Graphics on QNX is Screen,
not X11/Wayland by default; sockets are a library, not a syscall.

---

## 6. Porting software: the aports way

QNX aports is a fork of Alpine's aports. Procedure, condensed from the
[porting codelab](https://qnx.github.io/codelabs/porting-alpine-package-qnx/), which uses gtk4 as the
worked example:

1. **Start from the latest Alpine _stable_ branch**, not `master`/`edge`. Find the APKBUILD via
   <https://pkgs.alpinelinux.org/packages> → Git repository link.
2. **Map the category**: Alpine `main/` → QNX `core/`; Alpine `community/` → QNX `extra/`.
3. **Rewrite attribution and revision**:
   ```diff
   -# Contributor: Rasmus Thomsen <oss@cogitri.dev>
   -# Maintainer: team/gnome <...>
   +# Alpine-Contributor: Rasmus Thomsen <oss@cogitri.dev>
   +# Alpine-Maintainer: team/gnome <...>
   +# Maintainer: Your Name <you@example.com>
   -pkgrel=3
   +pkgrel=0
   ```
4. **Rename dependencies** that changed prefix (`py3-*` → `python3-*`) and confirm each exists:
   ```bash
   find ~/aports -name APKBUILD | xargs grep -l "pkgname=" | xargs grep "pkgname=python3-cairo"
   ```
   A missing makedepend produces a confusing `ERROR: unable to select packages`; do not leave it implicit.
5. **Test source changes in the unpacked tree, never through `abuild -r`.** `abuild -r` wipes `src/`.
   ```bash
   abuild clean && abuild unpack && cd src/<pkg>-<ver>
   meson setup build && ninja -C build      # or cmake/make
   ```
6. **Generate the patch properly**: `a/` and `b/` prefixes (not `./` and `.orig`), one patch per logical
   change, named `NNN-descriptive-kebab-case.patch`, added to `source=`, then `abuild checksum`.
   QNX's `patch` is BusyBox and **rejects fuzz that Alpine accepts** — so validate against the QNX tree.
7. **Build and validate**:
   ```bash
   abuild -r -c -K                            # -r recurse deps, -c keep on failure, -K keep src
   sudo apk add --allow-untrusted ~/packages/extra/<arch>/<pkg>-<ver>-r0.apk
   ```

The validation gate worth internalising, because each line catches a different lie:

```bash
abuild clean && abuild -K unpack prepare        # `prepare` applies patches; `unpack` alone does not
abuild clean && abuild -r -c -K                 # build, tests, expected APKs
find pkg -name '*.so*' | sort                   # subpackage split correct
readelf -d pkg/*/usr/lib/*.so.* | grep NEEDED   # every non-libc NEEDED covered by depends=
git status                                      # only intended files touched
```

`readelf` matters most: a missing runtime dependency builds fine, tests fine, and fails only on a
machine that does not already have the library — which is every fresh device you flash.

Conventions from `qnx-agent-skills` that apply to any port: prove claims with command output, never patch
an untested change, and let a human own the commit history.

---

## 7. Hardware: drivers are processes

The single biggest adjustment from Linux. There is no `dmesg` telling you a driver bound to a device
unless that driver said so; you check `pidin`, you check `/dev`, you check `slog2`.

### 7.1 Discovery and bring-up pattern

```bash
pidin ar | grep -E 'sensor|i2c|pci|usb|screen|io-sock'   # what's running, with arguments
ls -l /dev /dev/sensor                                   # what got published
waitfor /dev/<name> <timeout>                            # block until a resmgr appears
usb -vvv                                                 # USB tree, VID/PID, speeds
sudo pidin -p pci-server lib                            # which PCI modules are loaded, from where
```

`waitfor` is the correct synchronization primitive for boot scripts and test harnesses. Do not `sleep`
and hope.

Driver arguments carry the hardware configuration, e.g. `i2c-dwc-rpi5 -p0x1f00074000 -c200000000 -q0xa8`.
Those are the bus base address, clock, and I2C address — read them off `pidin ar`, not off a blog post.

### 7.2 Cameras (QNX Sensor Framework + Camera Library)

The camera path is the best-documented hardware integration in the codelab set, and the one claw-nx
would use for any vision work.

- A **camera unit** is a number defined by the sensor service's config file, not by a physical
  connector. `sensor -c /etc/config/sensor/sensor_rpi5.conf` (8.0.5 Pi 5) or
  `/system/etc/config/sensor/camera_module3.conf` exposes units; on the 8.0.5 QSTI image
  Camera Module 3 on DISP0 is **unit 3**, DISP1 is **unit 4**, and units 1–2 are simulated streams.
- Restart the sensor service to change configuration:
  ```bash
  sudo slay <sensor-pid>
  sudo sensor -U 521:521 -b external -r /data/share/sensor -c /system/etc/config/sensor/camera_module3.conf
  ```
- Frame format is per-config: `nv12` for the IMX708 module, `ycbycr` for the simulator. Handle the
  format you actually configured; the Python helper in the MediaPipe codelab deliberately rejects
  anything but NV12 rather than silently misrendering.
- C API (`libcamapi`, headers under `/usr/include/camera` — the codelab says the headers are more
  current than the 7.1 docs): `camera_get_supported_cameras()` → `camera_open()` →
  `camera_set_vf_property(handle, CAMERA_IMGPROP_CREATEWINDOW, false)` (you present, not the camera) →
  `camera_start_viewfinder(handle, cb, status_cb, &ctx)` → `camera_stop_viewfinder()`.
- Frames arrive on a **viewfinder callback thread** as `camera_buffer_t` with a `framedesc.nv12`
  (Y plane + interleaved UV at `uv_offset`, with `stride`/`uv_stride`). Convert with
  `cv::cvtColorTwoPlane(y, uv, out, cv::COLOR_YUV2RGB_NV12)`. Producer/consumer: copy or queue, never
  block the viewfinder thread inside inference.
- Multiple simultaneous streams need `camera_mux -n N`, and `fullscreen-winmgr` must be stopped first
  (`sudo slay fullscreen-winmgr`), otherwise multiplexing is blocked.

Bounding every frame wait is a design requirement, not a nicety — the Python helper uses the QNX pulse
timeout APIs so a dead camera produces `TimeoutError` instead of a hung process.

### 7.3 Disks, PCI, and boot-time mounting

NVMe on Pi 5 ([codelab](https://qnx.github.io/codelabs/rpi5-using-nvme-ssd/)) is the template for any
block device:

```bash
source ~/qnx800/qnxsdp-env.sh
scp ${QNX_TARGET}/aarch64le/sbin/devb-nvme ${QNX_TARGET}/aarch64le/sbin/mkqnx6fs qnxuser@<target>:.
# on target: install to /usr/bin, chmod 755, then
export PCI_CAP_MODULE_DIR=/proc/boot     # QSTI keeps pci modules in the boot image
sudo -E devb-nvme disk name=nvme
ls /dev/nvme*                            # /dev/nvme0, /dev/nvme0t12 ...
sudo fdisk /dev/nvme0                    # delete FAT32, create type 179 (QNX6), save
mount -e /dev/nvme0                      # re-enumerate partitions -> /dev/nvme0t179
sudo mkqnx6fs /dev/nvme0t179
sudo mount /dev/nvme0t179 /mydata
```

To survive reboot, append to `/system/etc/startup/post_startup.sh` — and include the `waitfor` calls,
because these are asynchronous servers:

```sh
export PCI_CAP_MODULE_DIR=/proc/boot
devb-nvme disk name=nvme
waitfor /dev/nvme0
mount -e /dev/nvme0
waitfor /dev/nvme0t179
mount /dev/nvme0t179 /mydata
```

### 7.4 Networking

`io-sock` is the socket stack process; `ifconfig`, `dhcpcd`, `ssh`, `curl` sit on top. A minimal image
needs it started explicitly (`io-sock -m phy -m pci -d vtnet_pci`) and needs CA trust installed before
`apk` over HTTPS works (`update-ca-trust extract --init`). On QSTI these are already done for you.

For claw-nx, this is the layer that carries Buoy traffic, the adapter's HTTP, and OpenClaw's outbound
calls — and the layer whose latency must stay **off** the rule-evaluation path.

---

## 8. Images and boot

Two builders appear across the codelabs:

- **`mkqnximage`** — the quick-start tool. Reads `~/qnx800/images/qemu/qemu/local/*` (options, snippets,
  boot files) and produces `output/ifs.bin` + `output/disk-qemu.vmdk`, then optionally launches QEMU.
  `--run` boots, `--run=-h` boots headless, `--stop` stops, `--getip` prints the guest address.
- **`qapkimgen`** — builds a *minimal* APK-based image from a preset
  (`./presets/x86_64-qemu-uefi.preset`), used by the Epiphany codelab. This is how you get a QNX that is
  kernel + shell + apk and nothing else.

On a minimal image **you are the init system**. The IFS bootloader looks for `/bin/init` on the real
filesystem and runs it. Minimum viable init, in order:

```sh
on -p 98 /usr/bin/fsevmgr
on -p 98 /usr/bin/pipe   ; waitfor /dev/pipe
on -p 98 /usr/bin/mqueue ; waitfor /dev/mqueue
# tmpfs on /tmp (devb-ram + mkqnx6fs + mount + chmod 1777) — without it sudo cannot allocate memory
on -p 98 sh -c 'random -l devr-virtio.so' ; waitfor /dev/random
on -p 98 sh -c 'io-sock -m phy -m pci -d vtnet_pci' ; waitfor /dev/socket
on -p 20 dhcpcd -bq
on -p 20 /usr/bin/sshd
io-hid -dps2ser-vm kbd:kbddev:vmware:mousedev ; waitfor /dev/io-hid/io-hid
drm-virtio -u qnx & sleep 2
screen -c /usr/share/screen/graphics-virtio-virgl.conf -u qnx ; waitfor /dev/screen/command
```

`on -p N` sets priority — the mechanism claw-nx's architecture depends on. Two working rules from that
codelab: **create multi-line config files on the host and `scp` them**, because a fresh minimal image
has no `/tmp` or pipes to author them with; and **`xres`/`yres` in the QEMU command must equal
`video-mode` in the Screen config**, or you get black borders and a smaller-than-expected desktop.

---

## 9. Graphics, AI, and the desktop stack

- **Screen** is the display server and window system. Everything graphical goes through it: native
  apps (`SCREEN_PROPERTY_*`), SDL (`SDL_VIDEODRIVER=qnx`), Weston (a `qnx-screen-backend.so`), Godot
  (QNX Screen, `--rendering-driver opengl3_es`).
- **Khronos on QNX**: EGL + GLES via `qnx-egl`/`qnx-gles`, configured in files like
  `graphics-virtio-virgl.conf` with `egl-dlls`, `glesv2-dlls`, `gpu-dlls`, `wfd-dlls`. On Pi 5 expect
  Broadcom V3D; a correct run identifies itself (`GLES vendor='Broadcom' renderer='V3D ...'`).
- **Wayland** exists only as Weston-on-Screen. Godot's QNX port does not support Wayland; do not
  design around it.
- **SDL2** is present (`sdl2-compat`); the QNX video driver is selected with `SDL_VIDEODRIVER=qnx`.
  Verify hardware acceleration rather than assuming: SDL will happily fall back to software unless you
  check the renderer name and flags, as the MediaPipe Python demo does.
- **Presenting a frame with Screen + EGL natively** — the pattern from the MediaPipe C++ sample, and the
  one to copy for any vision pipeline that wants GPU presentation without a toolkit:
  1. `screen_create_context(&ctx, 0)` → `screen_create_window(&win, ctx)`; read `SCREEN_PROPERTY_SIZE`,
     set `SCREEN_PROPERTY_USAGE = SCREEN_USAGE_OPENGL_ES2 | SCREEN_USAGE_OPENGL_ES3` and
     `SCREEN_PROPERTY_FORMAT = SCREEN_FORMAT_RGBA8888`.
  2. `eglGetDisplay(EGL_DEFAULT_DISPLAY)` → config with `EGL_WINDOW_BIT`, `EGL_OPENGL_ES3_BIT_KHR`,
     `EGL_RED/GREEN/BLUE/ALPHA_SIZE = 8` → `eglCreateContext` (client version 3) →
     `eglCreateWindowSurface(display, config, (EGLNativeWindowType)win, ...)` → `eglMakeCurrent`.
  3. One texture attached to `GL_COLOR_ATTACHMENT0` of a `GL_READ_FRAMEBUFFER`, `GL_DRAW_FRAMEBUFFER` at 0.
  4. `glTexImage2D` the frame — honour the stride: `GL_UNPACK_ROW_LENGTH = step / 3` (pixels) and
     `GL_UNPACK_ALIGNMENT` from `step & 3`, then `glBlitFramebuffer(..., GL_LINEAR)` and `eglSwapBuffers`.
  5. Flip the frame vertically (`cv::flip(m, out, 0)`) before upload — GL's origin is bottom-left, and
     this is the classic upside-down-camera bug.
  6. Input: `screen_get_event()` then `SCREEN_PROPERTY_TYPE`; a key press is
     `SCREEN_EVENT_KEYBOARD` with `SCREEN_PROPERTY_FLAGS & SCREEN_FLAG_KEY_DOWN`.
  Camera frames arrive on a callback thread, so copy (`frame.clone()`) into a mutex/condvar handoff rather
  than blocking the viewfinder while inference runs — that stall is a real frame-drop source.

Inference, all CPU-first unless stated:

| Stack | Install | Notes |
| --- | --- | --- |
| TFLite | `tflite-runtime python3-tflite-runtime` | `num_threads=4` → XNNPACK; TFLite API identical to Linux; models transfer unmodified |
| MediaPipe (Python) | `mediapipe` + PySDL2 | Tasks API only; camera comes from QNX Camera Library, **not** `cv2.VideoCapture(0)` |
| MediaPipe (C++) | `bazel6 cmake ninja opencv-dev qnx-sensor-framework-dev` + `qnx-ports/mediapipe` | QNX code lives in `qnx_defs.cc/.h`; `./build_qnx_examples.sh` |
| llama.cpp | `llama.cpp*` + shader toolchain | `-ngl 0` CPU, `-ngl 99` Vulkan; `--device BLAS` on Pi 5 |

Two measurement habits the codelabs enforce, worth copying: run one **warmup** inference before timing
(XNNPACK compiles kernels on first call), and report **prefill (pp) and generation (tg) separately** —
in the validated QEMU/Venus setup Vulkan won on generation (~1.6×) and sometimes lost on prefill.

---

## 10. Driving QNX with a coding agent

This is the highest-leverage part for claw-nx, and the codelabs are unusually candid about it.

**Two ways to run a model on the target:**

- `claude-code-qnx` — extracts the JS bundle from the official Bun binary and runs it under QNX Node
  with a Bun-compat shim. Needs Node 18+, `npm config set prefix '~/.local'`, and (per the codelab)
  `node extract.js --version 2.1.196`. Paid service.
- `gemini-cli-qnx` — extracts the npm bundle, runs under QNX Node. Auth **must** be "Gemini API Key".
  Free tier available.

Both benefit from a system-prompt file (`~/.claude/CLAUDE.md`, `~/.gemini/GEMINI.md`) that states the
truths an agent will otherwise get wrong:

```text
You are running on QNX OS 8.0, possibly a QEMU VM or a Raspberry Pi.
QNX is not Linux, though it is nearly POSIX compliant.
package management is apk, like Alpine; QNX-specific packages are prefixed qnx-.
clang, clang++ and python3 are available. sudo password is qnxuser.
shell note: with `set -u`, do not expand "$@" unless $# > 0.
```

**`qnx-agent-skills`** is the more structured option: one router skill (`qnx-porting`) plus focused
skills for platform facts, Alpine porting, apk packaging, patch creation, reporting, and skill authoring.
One copy of the skills on disk; `.claude/skills`, `.codex/skills`, `.agents/skills` are symlinks to
`../skills`. Start the agent inside the clone; if your client only scans a global directory, run
`./setup.sh claude|codex|agents`.

Three prompts are the whole workflow:

1. *"Can you see the skills? List them."* — a correct answer names seven and calls `qnx-porting` the
   router. A Linux-flavoured answer means discovery failed.
2. *"Connect to my target and show me the aports tree."* — expect real `uname -a` output and a tree
   path, not a claim of connection. It records what you tell it in `TARGET.md`.
3. *"Port `<package>` and write the report."* — routes, builds natively, patches, runs the validation
   gate, writes `projects/apks/<pkg>/REPORT.md`.

Permission reality, stated by the codelab itself: Claude Code's auto-mode classifier blocks the
"send a password over SSH, write it on the target" step, so the on-target workflow stalls. Manual mode
plus the allow-rules in `settings.template.json` (`Bash(sshpass:*)`) is the recommended setup. The two
"faster" levers — passwordless `apk` via `/etc/sudoers.d/` and
`claude --dangerously-skip-permissions` — are explicitly throwaway-local-image only. The clean fix is
SSH keys. And note `TARGET.md` is tracked: a password written there can be committed.

Guardrails worth keeping regardless of client: the agent may use `git status/log/diff/show` freely and
may create a throwaway repo inside `src/` to format a patch, but it does not `push`, does not commit on
a tree a human reviews, and does not run `reset --hard`/`checkout --`.

---

## 11. What this means for claw-nx

The repo's architecture (see [architecture.md](architecture.md)) asks QNX for four things. Here is how
each maps onto the mechanics above, and where the risk actually sits.

| Need | QNX mechanism | Evidence to produce | Risk |
| --- | --- | --- | --- |
| Deterministic rule timing | threads + priorities (`on -p`, `SchedSet`), monotonic timers | stage timings under CPU/IO load; jitter histogram | Wi-Fi and disk work leaking onto the rule thread |
| Local device coordination | message passing (`MsgSend/Receive`), bounded queues | queue depth/overload behavior under burst | unbounded queues hiding overload |
| Durable upstream outbox | qnx6 filesystem on a real partition (`mkqnx6fs`, §7.3) | restart with the adapter down, then reconnect | storage-full behavior undefined until tested |
| Observable state | `slog2` buffers per subsystem, `pidin` for liveness | `slog2info -b` excerpts tied to event IDs | ad-hoc `printf`, no correlation IDs |

Concretely, the home-lab split this repo should keep:

- **Flashing firmware is not a QNX job.** ESP32/ESP8266 flashing happens from a Linux host (esptool /
  ESP-IDF). QNX receives the *observations* over the network. Do not try to make the QNX Pi a flasher;
  it buys nothing and costs a USB stack fight.
- **Reading sensors has two distinct paths**, and they must not be conflated:
  - *Network sensors* (ESP8266 + DHT11, the neighbor weather station): plain HTTP/UDP/MQTT client work
    over `io-sock`. Cheap, lossy, latency-variable — therefore **off** the rule path, into a bounded
    queue with freshness timestamps.
  - *Attached sensors* (Camera Module 3, I2C, GPIO): resource managers and the Sensor Framework, with
    `waitfor` for readiness and `pidin ar` for configuration truth.
- **Communicating to hosts** is `io-sock` + SSH/HTTP. Keep it in its own process at lower priority so a
  stalled socket never delays an alert, which is exactly the "weather ingress is its own process"
  rule already written into the architecture.
- **QNX owns the deadline; OpenClaw owns the language.** The 15-second acknowledgment window and the
  warning-two escalation are local timers. OpenClaw's personality response arrives as a *candidate*
  that is accepted only if revision and expiry still match — the codelab pattern of validating a
  returned frame/renderer/format rather than trusting it.
- **The QEMU guest cannot validate the interesting half.** It has no Wi-Fi, no GPIO, no Buoys. Use it to
  develop and prove build/porting/IPC/timing logic; move to the Pi for anything touching radios,
  cameras, or device transports. Say which one produced a given piece of evidence.

Minimum experiment that de-risks the whole architecture, in order:

1. Boot QSTI on Pi 5, `apk add` a toolchain, confirm `uname -a` and `TAGID`.
2. Write a two-thread program: one thread evaluates a temperature rule on a monotonic timer, another
   does a blocking HTTP fetch. Log both with `slog2`. Then saturate with `while :; do :; done &` and
   show rule jitter.
3. Add a qnx6 partition, append the `post_startup.sh` block from §7.3, and prove the outbox survives a
   reboot with the network unplugged.
4. Only then wire the Buoys and OpenClaw.

---

## 12. Command cheat sheet

```bash
# identity / state
uname -a
sudo use -i /proc/boot/procnto-smp-instr | grep TAGID
pidin ar | grep <name>            # running processes + arguments
pidin -p <name> lib               # mapped shared objects
df -h ; mount                     # filesystems

# packages
apk update ; apk search X ; apk info -e X ; sudo apk add X X-dev
apk --root <sysroot> add --no-scripts X

# processes
slay <name>            # ask (y/N per process)
slay -f <name>         # force
on -p <prio> <cmd>     # start at priority
waitfor /dev/<node> N  # wait for a resource manager

# logs
slog2info ; sudo slog2info -b <buffer> ; slog2info -w

# filesystems / disks
fdisk /dev/<disk>      # type 179 = QNX6
mount -e /dev/<disk>   # re-enumerate partitions
mkqnx6fs /dev/<part>
mount /dev/<part> /mnt

# networking
ifconfig ; netstat ; usb -vvv ; sudo pidin -p pci-server lib

# builds
abuild clean && abuild -K unpack prepare
abuild -r -c -K
abuild checksum
file <artifact>        # interpreter should be /usr/lib/ldqnx-64.so.2
```

---

## 13. Failure modes worth memorising

| Symptom | Real cause | Fix |
| --- | --- | --- |
| `apk` cannot verify HTTPS | no CA store on minimal image | `update-ca-trust extract --init` |
| `sudo: unable to allocate memory` | `/tmp` not mounted; init died before TMPFS | check serial console for last `INIT` line |
| `dbus-run-session: failed to create pipe` | `/dev/pipe` not running | fix `/bin/init` order |
| blank white browser page, no error | fonts missing | `apk add font-dejavu` |
| browser toolbar missing | kiosk shell instead of desktop shell | `weston.ini` → `shell=desktop-shell.so` |
| black borders around desktop | QEMU `xres/yres` ≠ Screen `video-mode` | change both together |
| mouse dead in QEMU | virtio input devices added | remove `-device virtio-mouse-pci`; check `io-hid` started before Screen |
| `devb-nvme` fails on QSTI | PCI modules live in the boot image | `export PCI_CAP_MODULE_DIR=/proc/boot` |
| camera shows colour bars | simulated unit, or wrong unit number | check `sensor -c` config; use `--camera-unit` |
| frame wait hangs | another app holds the camera unit | bound the wait; `slay` the holder |
| `ERROR: unable to select packages` | makedepend missing from QNX aports | port the dep, or declare it in the PR |
| `unknown type name '__s32'` | Linux kernel header types | QNX patch, tested before packaging |
| patch rejects with fuzz | QNX `patch` is BusyBox | regenerate against the QNX tree, `a/`+`b/` |
| package builds and tests, fails on device | missing runtime dep | `readelf -d ... \| grep NEEDED` vs `depends=` |
| agent answers with `apt` | skills not loaded | start agent inside the repo, or `./setup.sh` |
| agent stalls on sudo/SSH in auto mode | classifier blocks the password step | manual mode + allow-rules, or SSH keys |

---

## 14. Where to look things up

Ordered by how often they beat guessing:

1. **The target itself.** `/usr/include/<subsystem>` (the codelab notes the libcamapi headers are more
   current than the published docs), `use -i <binary>`, `pidin ar`, `apk search`, `pkg-config --list-all`.
2. **The codelab set** — <https://qnx.github.io/codelabs/>, source at
   <https://github.com/qnx/codelabs> (`markdown/<name>/`).
3. **QNX Everywhere docs** — <https://www.qnx.com/developers/docs/qnxeverywhere/index.html>, including
   the [QSTI on QEMU](https://www.qnx.com/developers/docs/qnxeverywhere/com.qnx.doc.target_images/topic/qsti_qemu/getting_started.html)
   getting-started page.
4. **`qnx-agent-skills`** — <https://github.com/qnx/qnx-agent-skills>. Read `AGENTS.md`, then
   `skills/qnx-porting/SKILL.md`; `qnx-platform-facts` is the distilled list of "things Linux people get
   wrong here".
5. **Package repos** — <https://repo.oss.qnx.com>, and the aports tree you actually have on the target.

The codelab this guide leans on most for procedure, per topic:

| Topic | Codelab |
| --- | --- |
| license | `get-non-commercial-qnx-license` |
| QEMU target | `setup-qsti-qemu-on-ubuntu`, `qsti-qemu-on-wsl` |
| porting | `porting-alpine-package-qnx` |
| cross-compiling | `apk-based-cross-compile` |
| agent workflow | `qnx-agent-skills`, `claude-code`, `gemini-cli-qnx` |
| cameras | `configure-multiple-camera-sources-on-RPI5`, `mediapipe-camera-sample`, `mediapipe-camera-python` |
| inference | `mobilenet-tflite-qnx`, `running-llama-cpp-qnx` |
| graphics | `godot-codelab`, `epiphany-standalone-qnx`, `build-maelstrom-on-qnx` |
| storage | `rpi5-using-nvme-ssd` |

---

## Verify, don't assume

QNX 8 specifics are sparse in most model training data, and confident-sounding hallucinations about it
are worse than admitting ignorance. Before any QNX claim lands in code, a bead, or a README, run the
command that proves it:

| Claim | Proof |
| --- | --- |
| "this API exists" | `grep -r <symbol> /usr/include` on the target |
| "this package exists" | `apk search` |
| "this is installed" | `apk info -e` |
| "this is the OS version" | `use -i /proc/boot/procnto-smp-instr \| grep TAGID` |
| "the driver is running" | `pidin ar \| grep <driver>` |
| "the device node exists" | `ls -l /dev/...`, `waitfor` |
| "the build produced QNX binaries" | `file` → `ldqnx-64.so.2` |
| "it links at runtime" | `readelf -d \| grep NEEDED` vs `depends=` |

If the check cannot be run — no target, no package — say so and label the statement as unverified.
