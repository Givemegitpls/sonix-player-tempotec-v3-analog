# Building the image

Everything here is done on a Linux host. The result is one file,
`sonix-packer/out/v3_analog.upt`: the TempoTec V3 Analog's own update image,
built on top of the vendor's OFW **1.3** with this player in place of the stock
one.

The stock firmware is **not** in the repository — it is the vendor's, and the
port only carries what it adds to it. You need one copy of it (below), and
nothing else that is not public.

This document builds one image from the source as it stands. Taking a newer
upstream Sonix release into the tree is a different job, with its own recipe:
[docs/UPDATING.md](UPDATING.md).

---

## 0. What you need

A Linux host (x86_64) with **docker**, `git`, the usual shell utilities the
scripts call (`sed`, `stat`, `date`, `md5sum`, `id`), about 6 GB of free disk, and
an internet connection for the first build. Both compilers the build uses live in
images this repository carries the recipes for, so there is no list of packages to
install.

```sh
docker build -t tempotec-player-build sonix-player/docker   # builds the player
docker build -t tempotec-fw-tools sonix-packer/docker       # packs the image
```

Both build on a base image pinned by digest, so the OS underneath does not
drift; what `apt-get` installs comes from the distribution's repositories at
build time. Neither has to be built by hand: `sonix-player/docker/build.sh`
builds its own image on every run (docker reuses the layers of an unchanged
`Dockerfile` in a second), and the packer builds its image on the first run
because it cannot run `7z`, `mkfs.ubifs`, `genisoimage` or `ubi_reader` without
it — none of which a normal host has.

What the images carry, in one line each: the player's image has the native
compiler, autotools, makeinfo and the archivers that `rockboxdev.sh` and the
library `configure` scripts need, because the MIPS toolchain and FreeType are
built from source; the packer's has the firmware tools.

If you would rather have the player's packages on the machine itself, it builds
on the host too — see "Building on the host", at the end. The packer does not:
every tool it runs goes through `docker run`, so it stops without docker.

---

## 1. Get the tree

```sh
git clone https://github.com/Givemegitpls/sonix-player-tempotec-v3-analog
cd sonix-player-tempotec-v3-analog
```

---

## 2. Get the stock firmware (OFW 1.3, recommended)

The port is built **on top of** the vendor's `v3_analog.upt`. Two vendor bases are
accepted — **1.3, recommended**, the build everything was measured against
(`VERSION.TXT`: `ver=2024-12-24T11:00:26+08:00`), and **1.0**, the older one
(`ver=2024-01-30T12:04:53+08:00`), whose kernel predates the battery and charging
rework. Either has to be taken whole: the bootloader and the kernel inside one
`.upt` must belong to the same base.

Neither is in this repository and no mirror is hosted here. Take one from the
vendor's update, from the box's own card, from TempoTec support, or from a forum
copy (the 4pda thread for the device has the 1.3). The vendor's own download page,
<https://www.tempotec.net/pages/firmware-download>, lists the V3's 1.0 today;
1.3 comes from support. Whatever the source, the pair of files that matter must be
one of these two rows:

| file inside the `.upt` | 1.3 | 1.0 |
|---|---|---|
| `UBOOT.BIN` | `1f54858d6b4e6f482a81a3378c0e5bf8` | `e1b0c012da7094b8a9686f15c9132ce1` |
| `UIMAGE.BIN` | `35889275f8bed2f967a18f6a8b66495c` | `49d032f87135aa70ec61d38b726dd2a2` |

The packer reads both digests and refuses anything whose bootloader is neither of
the two, or whose kernel is not the one that base's bootloader came with — a wrong
bootloader is the one mistake on this device that cannot be undone from a card, and
a mix of two images is the usual way to get one. It prints the base it recognised;
on 1.0 it also warns that the recommended base is 1.3. `STOCK_UBOOT_MD5=<md5>` is
the escape hatch for a base nobody has listed. A kernel of your own (§5, step 1)
replaces `UIMAGE.BIN` in that copy, and has to be a uImage no larger than the
stock one.

To look before you build:

```sh
# 7z lives in the packer's image, so nothing has to be installed for this
docker run --rm -v "$PWD":/w -w /w tempotec-fw-tools 7z l v3_analog.upt   # the six files inside the ISO
docker run --rm -v "$PWD":/w -w /w tempotec-fw-tools 7z x v3_analog.upt -ostock-unpacked
md5sum stock-unpacked/UBOOT.BIN stock-unpacked/UIMAGE.BIN
```

Put the image where you like and pass its path to the packer with `STOCK=`
(see step 6).

---

## 3. Build the player

Nothing to do here either: step 5 builds the player in the image
`sonix-player/docker` describes and puts the binaries next to itself. On a
machine with nothing but docker that is the whole recipe; the step is in this
document because it is where the time goes.

It runs on every packer run, not only when the binaries are missing: `make`
answers "nothing to do" in a second when the sources have not changed, and a
binary left from an earlier build would otherwise be packed into an image that
claims to be this commit's. `SKIP_PLAYER_BUILD=1` packs the binaries that are
already in `sonix-packer/`, for a run that only wants to repack.

To build the player on its own, without packing:

```sh
sonix-player/docker/build.sh
```

That is `make target -j"$(nproc)"` in that image, with the tree mounted at its
own path and the container running as you — the outputs are ordinary files of
yours, in the tree. Anything `make` takes goes through: `build.sh target -j2`
builds with two jobs, `build.sh clean` wipes the objects. Not `host`, though:
the image carries no SDL, FreeType, opusfile, wavpack or ALSA headers, so the
simulator is a build on the machine and nothing to do with this image (below).

The addons that live on the card (`Addons/*.so`) are **not built here**: they are
their own repository, [sonix-player-addons](https://github.com/Givemegitpls/sonix-player-addons),
which carries this tree as a submodule and builds against these headers and this
ABI. What this tree keeps is the published surface they link against,
`src/addon/exports.list`: `make target` links with it, and
`tools/addon_exports.sh` regenerates it from the objects plus
`src/addon/exports.addons` when the interface modules change. The addons'
documentation is `docs/ADDONS.md` in that repository — the interface, the card
layout, the thread rules, the build, and one section per addon.

**The list must be regenerated after adding a public function**, and the failure
is not a build failure but a check: `make target` links fine against a stale
list, and then `make check-exports` (the CI runs it, and so does the package
workflow before it will publish anything) stops with

```
*** ERROR: src/addon/exports.list is stale -- an addon would fail to dlopen().
```

and a diff of the names that appeared or disappeared. A new settings page, a new
`audio_*`/`eq_*` entry point, any function an addon could link against, is
enough: `2026-12-07`, the EQ page alone added `eq_get_band_tenths`,
`eq_response_curve`, `audio_get_bit_perfect` and dozens of audiobook accessors.
The step is one command, and it has to run **in the build container**, not on the
host: the list is a function of the objects, the toolchain and the directory
layout, and a host-side run disagrees with both (measured 2026-12-07: 221 added
and 209 removed on the host against the real 14 and 2 in the container, while the
totals matched -- exactly the trap `Makefile`'s `regen-exports` comment warns
about). From the repository root:

```sh
sonix-player/docker/build.sh regen-exports   # rewrites src/addon/exports.list
sonix-player/docker/build.sh check-exports   # must say: the list matches the player
git add sonix-player/src/addon/exports.list  # commit it with the change that caused it
```

It prints how many names it kept (`exports.list: N names from M objects`), and a
rebuilt player is needed for the new list to take effect in the link. Because the
list is checked in and the check runs in CI, forgetting the step fails the
release, not the build — the binary is already correct by then.

The **first** run does four things by itself and takes a while (20–60 minutes
on a laptop), all of it inside the container:

1. builds the Rockbox MIPS cross toolchain into `sonix-player/rockbox-toolchain`
   (binutils, gcc 9.5, Linux headers, glibc 2.27 with `--enable-oldest-abi=2.16`
   so that the device's glibc 2.16 is satisfied);
2. downloads and cross-builds FreeType, static, into `freetype-target/`;
3. downloads and cross-builds libogg, libopus, opusfile and libwavpack, static,
   into `audio-target/`;
4. clones LVGL v9.6.0 and builds the player itself.

Later runs go straight to step 4 and take a couple of minutes: all four live in
the tree, not in the image, so they are built once.

The toolchain build stops after alsa-lib, on purpose: the steps after it
(libffi, zlib, glib, expat, dbus) are the libraries of a Bluetooth userland
built from source, and this port does not link them — its Bluetooth userland is
prebuilt, in `sonix-packer/assets`, and the player links `libc` and `libasound`
out of the sysroot and nothing else. `rockboxdev.sh --without-bluetooth-libs`
says so, finishes, cleans its workspace and exits 0; without the flag it tries
those steps and dies in glib's `configure`, which finds no gettext.

If a toolchain already exists — from another checkout of this port, or from an
earlier build — point the build at it instead of rebuilding: `TOOLCHAIN_DIR` is
not a thing, the Makefile's variable is `ROCKBOX_TOOLCHAIN_DIR`, and
`sonix-player/docker/build.sh` passes the environment through:

```sh
ROCKBOX_TOOLCHAIN_DIR=/path/to/rockbox-toolchain sonix-player/docker/build.sh
```

Two things can stall the downloads on some networks; both have a way around
them:

- FreeType comes from `download.savannah.gnu.org`. If that stalls, fetch
  `freetype-2.13.3.tar.xz` from SourceForge by hand and drop it in
  `sonix-player/` — the Makefile uses it instead of downloading.
- LVGL is cloned from GitHub. A half-finished clone leaves `sonix-player/lvgl/`
  behind; remove that directory before retrying. With no network at all, put a
  `v9.6.0` checkout there by hand instead — the clone runs only when the directory
  is absent. `make clean` needs neither the clone nor the version in it.

An incremental run is not proof that the tree compiles. `make` compares mtimes
against `build_target/`, so when the objects are newer than every source — after
a build that already saw this tree, or a `git` operation that rewrote nothing —
it links nothing and exits 0. (`Scanning source files...` proves nothing either
way: `compile_commands.json` is a `.PHONY` target, so that line prints on every
build.) Wipe the objects to force it; `clean` removes `build_*` and the binaries
and leaves the toolchain, FreeType and the audio libraries where they are:

```sh
sonix-player/docker/build.sh clean
sonix-player/docker/build.sh
```

The build ends with three files in `sonix-player/`:

```
sonix_player         the player, stripped (7.4 MB)
sonix_player_debug   the same binary with its symbols, for gdb (41 MB)
sonix_launch         the launcher that reboots the device if the player exits
```

and with a check that matters:

```
check-abi: no symbol beyond glibc 2.16.
```

If that line says something else, do not flash the result: the binary asks for
a glibc symbol the device does not have, and the device will boot-loop instead
of starting the player.

To build the SDL simulator instead (no toolchain, no device) install
`libsdl2-dev libfreetype-dev libopusfile-dev libwavpack-dev libasound2-dev`
(Debian names; `sdl2 freetype2 opusfile wavpack alsa-lib` on Arch), then:

```sh
make host
./sonix_player_host
```

This one is a host build on purpose: the image has no SDL, and the simulator is
only ever run on a desktop.

---

## 4. Where the binaries come from

`sonix-packer/sonix_player` and `sonix_launch` are the copies the packer installs
into the rootfs. It rebuilds and copies them on every run (step 3), so they are
never older than the sources: an unchanged tree costs a second of `make`, a
changed one costs the compile. `SKIP_PLAYER_BUILD=1` leaves them alone.

---

## 5. Build the image

```sh
cd sonix-packer
STOCK=/path/to/v3_analog.upt ./v3_analog_packer.sh
```

With no `STOCK=` it looks for `sonix-packer/v3_analog_original.upt`; drop the
vendor image there if you prefer, that name is git-ignored. Keep it out of
`sonix-packer/build/`: that directory is cleared before the stock image is
unpacked, and the script refuses a stock image it is about to delete.

First it builds the player (step 3) and copies `sonix_player` and
`sonix_launch` next to itself, which `SKIP_PLAYER_BUILD=1` skips. Then, in order:

1. unpacks the stock ISO (it *is* an ISO, despite the extension);
2. extracts the UBIFS rootfs from `SYSTEM.UBI`;
3. deletes `usr/bin/hiby_player` and installs `usr/bin/sonix_player`, the
   launcher and `assets/BLAZE` + `assets/V3ANALOG` over the tree, and points
   `etc/init.d/S92_03_start_music_player` at the new launcher;
4. trims the stock libraries nothing in the image uses any more
   (`tools/trim_stock.py`): the deleted player's decoders — `libFLAC`,
   `libmp3lame`, `libwma`, `libaac`, `libmp3`, `libdsd2pcm`, `libmad`, and SDL —
   plus the stock `libglib-2.0.so.0.4000.0`, 7.45 MB in all, and the duplicate
   `usr/lib/libcrypto.so.1.0.0` (the copy in `/lib` is the one the loader
   finds). `libssl.so.1.0.0` stays: `wpa_supplicant`, `sshd` and `shairport`
   link against it and there is no second copy. The script fails the build if a
   remaining ELF file still names a library it removed. The point is headroom: the
   stock rootfs fills the volume exactly, and the 7.45 MB this frees is what a
   test unit needs to replace a 7.4 MB binary in place (a build from this packer
   measured 6.2 MB free on 2026-10-24);
5. repacks the rootfs with `mkfs.ubifs` (`-x lzo -e 0x1F000 -c 480 -m 0x800`,
   the geometry of this device's rootfs volume — it fails loudly if the tree no
   longer fits);
6. recomputes the digests in `UPDATE.TXT` (the updater checks them) and builds
   the ISO with `genisoimage`;
7. unpacks its own result and checks it: digests, files, modes, and that the
   Bluetooth userland in the image is the port's and not the stock one.

The result:

```
out/v3_analog.upt
```

with `UBOOT.BIN` carried through byte for byte and the stock `UIMAGE.BIN`
unless a kernel is installed on purpose.

Useful invocations:

```sh
STOCK=... DOCKER_IMAGE=tempotec-fw-tools ./v3_analog_packer.sh   # the defaults
./v3_analog_packer.sh verify                                     # re-check out/v3_analog.upt, build nothing
SKIP_PLAYER_BUILD=1 ./v3_analog_packer.sh                        # repack the binaries already in sonix-packer/
KERNEL_IMAGE=/path/UIMAGE.BIN ./v3_analog_packer.sh              # your own verified kernel; none is supported (docs/KERNEL.md)
VERSION_OVERRIDE=1.3.0/0.1.0 ./v3_analog_packer.sh             # name the build by hand
```

`OS_version` in `usr/resource/sonix/components/system-info.json` is the string
the player shows as **Operating system version**; the packer writes it per build
(a tag, a commit, or an md5 of uncommitted changes) and `build_version` is the
binary's own timestamp.

---

## 6. Flash it

1. Copy `out/v3_analog.upt` to the **root of the microSD card**, with exactly
   that name — the updater looks for `v3_analog.upt` and nothing else.
2. Charge the player above 30 % — the player's own update entry refuses below
   that, and it is right to: a flash that loses power halfway cannot be undone
   from the interface.
3. Start the update:
   - from the stock firmware: its own firmware-update entry, from the card;
   - from this player: **Settings → System → Update firmware → From SD card**;
   - or hold **Power + Prev** while switching on to enter recovery.
4. The device says "Upgrading…", then "Succeeded", and reboots.

`UBOOT.BIN` is never written by an update: the bootloader is the vendor's and
stays as it is, which is what keeps a failed flash recoverable from the card.

Going back is the same procedure with the vendor's own `v3_analog.upt`.

---

## 7. Streaming services

Qobuz, Tidal, Zvuk, Yandex Music and Spotify are **addons**, not part of the
image: each one is a folder on the card, `<card>/Addons/<id>/`, with its own
`addon.json`, its `addon.so` and whatever it keeps — application keys, the
account's session, a cache. The build is in another repository,
[sonix-player-addons](https://github.com/Givemegitpls/sonix-player-addons)
(`make pack` there produces the folder), and its `docs/ADDONS.md` has the card
layout, the sign-in for each service, and what is not verified yet.

Podcast Index and Last.fm are the two accounts the player itself still signs
requests with, and no keys for them are in this repository: they come from a
sealed `streaming-keys.bin` (or a plain `streaming-keys.ini`) that the packer
places in the rootfs — `streaming-keys.ini.example` has the shape.

A card written before the addons existed keeps working: on its first run each
addon reads the old `<card>/sonix/streaming.json` and
`sonix/streaming-session.json`, takes what it finds there for its own service,
and writes its own files. Nothing in `sonix/` is deleted, so a card that goes
back to an older build still finds what it had.

---

## 8. Distributing an image

The built `.upt` is a modified copy of the vendor's firmware: it contains
HiBy's binaries (`sys_server`, the stock codecs), Ingenic's kernel, the vendor
bootloader. Building it for yourself is one thing; publishing it is another, and
the vendor's licence does not allow that. Hence: this repository carries the
sources and the scripts, not an image.

What *can* be published is the player on its own, as the over-the-air package:
`make package`, and the CI that builds it, are in
[PLAYER-UPDATE.md](PLAYER-UPDATE.md).

---

## Building on the host

The image supplies the tools; the recipe is the Makefile, and it runs on the
machine just as well. What it needs there, beyond a C/C++ compiler and `make`:

```sh
# Debian / Ubuntu
sudo apt install build-essential git wget xz-utils bzip2 texinfo \
                 autoconf automake libtool libtool-bin pkg-config p7zip-full \
                 libgmp-dev libmpfr-dev libmpc-dev gawk bison gtk-doc-tools \
                 patch file python3 ca-certificates
# Fedora
sudo dnf install gcc gcc-c++ make git wget xz bzip2 texinfo \
                 autoconf automake libtool pkgconf-pkg-config p7zip \
                 gmp-devel mpfr-devel libmpc-devel gawk bison gtk-doc \
                 patch file python3 ca-certificates
```

`libtool-bin` is a package of its own on Debian and Ubuntu, and it is the one
that matters: `rockboxdev.sh` looks for the `libtool` script by name, and the
`libtool` package carries only the macros and `libtoolize`. Fedora's `libtool`
is the whole thing, `libtool` script included.

Then, from `sonix-player/`:

```sh
make target -j"$(nproc)"
```

The toolchain, FreeType and the audio libraries land in the tree exactly as they
do in the container, so the two can be mixed — a tree built once on the host can
be rebuilt in the image and the other way round. A toolchain that already exists
somewhere else is reused rather than rebuilt:

```sh
make ROCKBOX_TOOLCHAIN_DIR=/path/to/rockbox-toolchain target -j"$(nproc)"
```

`sonix-player/docker/Dockerfile` installs the same set, in Debian names; it is
the authoritative list, so a package missing there is missing here too. The gcc
prerequisites (`libgmp-dev libmpfr-dev libmpc-dev gawk bison`) and
`gtk-doc-tools` are on it because the toolchain and alsa-lib are built from
source, and the host build does the same.

