# Project hints

Read this before building anything. It exists because one session spent three hours
rebuilding a toolchain that was already on disk.

## Where the build artifacts actually live

A fresh clone has no build outputs: everything heavy is gitignored and lives inside
the tree, built on first use.

- `sonix-player/rockbox-toolchain/` — the MIPS toolchain (binutils 2.38, gcc 9.5.0,
  glibc 2.27 `--enable-oldest-abi=2.16`), 350 MB;
- `sonix-player/freetype-target/` and `sonix-player/audio-target/` — the static
  libraries the player links;
- `sonix-player/build_target/`, `sonix-player/sonix_player`, `sonix-player/sonix_launch`;
- `sonix-packer/out/*.upt` — previously built images.

`make ROCKBOX_TOOLCHAIN_DIR=<dir> target` reuses a toolchain that already exists.
Check there **first**; a full `make target` from scratch is 20-60 minutes and is
only needed on a machine that has none.

## An incremental build proves nothing after a merge

`sonix-player/docker/build.sh` is incremental, and `make` compares mtimes against
`build_target/`: when the objects are newer than every source it prints
`Scanning source files...`, links nothing and exits 0. To check that a merge
actually compiles, force it -- `./sonix-player/docker/build.sh clean` wipes only
`build_*` and the binaries, the toolchain and the library prefixes stay -- and
then run the build again. The link ends with `check-abi: no symbol beyond glibc
2.16` and the stripped `sonix_player` (7.4 MB from a 40 MB debug binary).

This tree carries its own `sonix-player/rockbox-toolchain` (350 MB),
`freetype-target/`, `audio-target/`, `build_target/` and
`sonix-packer/v3_analog_original.upt`, so it builds and packs without borrowing
anything from outside.

## The toolchain is a build artifact, not a package

Building it means compiling binutils, gcc and glibc from source. Its steps 7-11
(`libffi`, `zlib`, `glib`, `expat`, `dbus`) build Bluetooth-userland libraries that
**this port does not link**: the player needs `libc` and `libasound` from the
sysroot, and the Bluetooth userland ships prebuilt in `sonix-packer/assets`. The
shipped toolchain has alsa and nothing else in its sysroot — that is not an
accident.

`sonix-player/Makefile` therefore passes `--without-bluetooth-libs` to
`rockboxdev.sh`: the script skips steps 7-11, finishes, cleans its workspace and
exits 0. `make check-toolchain` is still what catches an interrupted run (gcc
present, sysroot without `libc`/`libasound`).

## Host packages: none

`sonix-player/docker/build.sh` builds the player in `sonix-player/docker`'s image
(tree mounted at its own absolute path, container runs as the calling user).
`sonix-packer/v3_analog_packer.sh` builds the player itself when
`sonix-packer/sonix_player` is missing, then packs in `sonix-packer/docker`'s image.
Do not apt-install build dependencies on the host: add them to the Dockerfile.

## Rakes this project has already stepped on

- `sonix-packer/sonix_player` and `sonix_launch` used to go **stale**: the packer
  built them only when missing. It now runs `docker/build.sh` on every run
  (`make` is a no-op in a second when nothing changed); `SKIP_PLAYER_BUILD=1`
  opts out deliberately.
- `sonix-player/tmp/` is rockboxdev.sh's workspace (tarballs + extracted sources,
  2+ GB). Gitignored; a failed run leaves it behind, a successful one keeps the
  tarballs and drops the extracted sources.
- `STOCK=` must not point inside `sonix-packer/build/`: the script clears that
  directory before unpacking. It now refuses such a path.
- `rockboxdev.sh` keeps its sources extracted between runs, so patches must be
  applied idempotently; they now are (forward dry run, then reverse).
- An interrupted toolchain build leaves `bin/…-gcc` without `libc`, and `make`
  treats that file target as done. Both `docker/build.sh` and `make check-toolchain`
  check the sysroot instead of the binary.
- An external toolchain reaches the build through two things, and it needs both:
  `docker run`'s `-v`/`-e` for it, and `?=` rather than `=` on
  `ROCKBOX_TOOLCHAIN_DIR` in the Makefile. A plain `=` there ignores the
  environment and builds a second toolchain into the tree, which looks like the
  passthrough not working at all.
- The packer's `warn()` writes to stderr: `$(os_version)` is captured, and a
  warning on stdout ends up inside the version string written into
  `system-info.json` (the `sed` that does it then dies on the newline).

## Simulator (host build)

`make host` in `sonix-player/` builds `sonix_player_host` (SDL2, offscreen OK). Run:

```
SDL_VIDEODRIVER=offscreen SONIX_SD_ROOT=/tmp/opencode/sd ./sonix_player_host > /tmp/opencode/host.log 2>&1 &
```

- Input is injected by writing to `/tmp/sonix/tap`: `x y` is a tap, `drag x1 y1 x2 y2` a drag.
- `touch /tmp/sonix/shot` asks for a screenshot; the PNG lands in `$SONIX_SD_ROOT/Screenshots/`.
- The app consumes the tap/shot files, so they do not stay in `/tmp/sonix/`.
- The simulator needs the language files or every label shows its key:
  `SONIX_LANG_DIR=sonix-packer/assets/BLAZE/usr/resource/sonix/language`, and a
  fresh `SONIX_HOST_STATE_DIR` goes through the welcome flow again.
- `sonix-player/docker/build.sh host` does NOT build the simulator: the image
  has no ALSA/SDL host headers. `host` is for a machine with those installed --
  run `make host` in `sonix-player/` directly.

## Updating to a newer upstream Sonix release

The tree carries upstream's history, so an update is `git merge <tag>` (upstream
remote, tag fetched), not a diff to apply by hand. The base of this image is
1.3.0 (`a488e25`); `docs/V3-ANALOG.md`, "Upstream base: 1.3.0", has the recipe.
The part that is easy to underestimate:

- Upstream writes the interface at 480x720; this board compiles it at 320x480
  through `SC()` (src/gui/shell/scale.h, pulled in by gui.h). New upstream UI
  arrives unscaled: `python3 tools/scale_gui.py --check src/gui/*.c` lists bare
  pixel literals in layout calls, `--write` wraps them, and the `#define`d sizes
  at the top of each page have to be wrapped by hand. Counts, milliseconds and
  percentages must not be wrapped.
- New icons need `icons_small.c` regenerated: run the `sonix-icons:latest` image
  (`python:3.12` + cairosvg + pillow, `tools/svg_to_lvgl.py --small-only`) with
  the tree mounted at its absolute path and `-u $(id -u):$(id -g)`. Do not
  regenerate `icons.c` -- it is upstream's and not compiled here.
- Language files: merge `assets/R3PII/.../language/*.ini` into
  `assets/BLAZE/.../language/` three-way (base = previous R3PII file, ours =
  BLAZE). Ours carries the V3 AK4493 strings, theirs the new keys.
- Upstream's boot-logo marker, its charging screen and its kernel modules do not
  apply here; the guards for the first two are in `bootlogo.c`
  (`bootlogo_board_supports()`) and in the AXP2101 read that fails at once.
- `SC()` wraps pixels only. A number in another space must not be wrapped:
  `topbar.c`'s `BATTERY_CAVITY_*` are 24x24 SVG coordinates that
  `draw_battery()` scales by `BATTERY_ICON_SIZE / 24` itself, and scaling them
  here shrank the level bar to two thirds of the cavity and shifted it. The same
  goes for percentages, blur radii in a 0..255 space, and counts.
- `SONIX_BATTERY_CAPACITY` / `SONIX_BATTERY_STATUS` take *paths* to files, not
  values: `printf '64\n' > /tmp/cap`, `printf 'Discharging\n' > /tmp/stat`. That
  is how the battery icon is checked in the simulator at a level, low and
  charging.
- Language files: a 3-way merge keeps "deleted on our side", so a key our old
  BLAZE file lacked stays missing while upstream has it, and the player shows
  the key itself on screen. After every merge, diff each `.ini`'s key set
  against upstream's and count duplicates (`uniq -d`); `docs/UPDATING.md`,
  step 5, has the loop. The loader keeps the **last** line of a key.

## Updating the player on the device: / and /tmp are not the same filesystem

`/` is a 52 MB UBIFS volume and it boots **100 % full** (the packer fills it).
`/tmp` and `/data` are not: `/tmp` is tmpfs, `/data` is UBIFS with ~36 MB free.
So `mv /tmp/sonix_player.new /usr/bin/sonix_player` is not a rename -- it is a
copy that needs the whole 7.7 MB free on `/` while the old binary is still
there, and it dies with `No space left on device` **after truncating the
target**. That is a player that cannot start again, on a device whose launcher
reboots when the player exits.

Safe recipe:

1. `cp sonix-player/sonix_player /data/sonix_player.new` (not `/tmp`), `chmod 775`,
   and `cp /usr/bin/sonix_player /data/sonix_player.prev` -- a rollback copy of
   the running build, which `/data` has room for;
2. free space on `/` if the copy will not fit. **Measured 2026-10-24** on a
   build made by the current packer: `/` is 52 MB with **6.2 MB free**, not the
   100 % full volume the older images were -- `trim_stock.py` already removed the
   stock decoders (`libFLAC`, `libwma`, `libmp3lame`, `libaac`, `libmp3`,
   `libdsd2pcm`, `libmad` are all gone), so that step of the old recipe is a
   no-op now. `rm` first, then copy; nothing else had to be deleted;
3. `rm /usr/bin/sonix_player`, then `cp /data/sonix_player.new /usr/bin/sonix_player`
   (UBIFS compresses it: 6.2 MB of free space took the 7.7 MB file and left
   1.6 MB), `chmod 775`, `md5sum` against the host build, `sync`, reboot.

A reflash restores the deleted libraries; the shipped `.upt` never had them
removed.

## Logs for a device test

Settings live in `/data/device_config.ini` and can be hand-edited (read back at
start). `[system] log_to_sd = 1` writes `/mnt/sd_0/.local/sonix_player.log`,
which is where the audio path prints its evidence: `set output to N`,
`PCM open on 'hw:…'`, `audio: buffer … frames (… ms), period … frames (… ms)`,
`jack changed, rerouting`. The kernel side of the optical route shows up in the
same file as `kernel: <4> … spdif_optical power on` / `OPTICAL_MOODE`.

`tools/keyinj.c` built statically (`mipsel-rockbox-linux-gnu-gcc -static -O2`)
drives the buttons from adb: `keyinj /dev/input/event1 116 164` wakes the screen
and presses play/pause. Push it to `/data`, not `/tmp`.

## The rootfs is exactly the volume's size, and it boots 100 % full

`mkfs.ubifs -c 480` is the whole volume, so the stock tree fills it. Anything
that adds files to the image without removing some (assets, a bigger player)
fails at the packer's `mkfs` or, worse, leaves no room to replace a binary on a
test unit. The packer therefore trims the stock libraries nothing uses
(`sonix-packer/tools/trim_stock.py`, run after `install_tree.sh`): the deleted
`hiby_player`'s decoders and the stock glib 2.40, 7.45 MB.

What must NOT be trimmed, because the rest of the firmware uses it:

- `usr/lib/libssl.so.1.0.0` -- `sbin/wpa_supplicant`, `bin/sshd`,
  `sbin/shairport` link against it, and there is **no** copy in `/lib`. Remove it
  and Wi-Fi never comes up (measured the hard way on 2026-10-24: the port is
  fine, `wpa_supplicant` is simply not running).
- `lib/libcrypto.so.1.0.0` -- the only copy; the duplicate in `usr/lib` may go.

The trim script checks the finished tree for ELF files that still name a
removed soname and fails the build if it finds one, so a wrong entry is caught
at pack time rather than after a flash.

## adb and the power cable are the same cable

One USB-C port carries both, so a measurement of the device **on battery** is
blind: unplugging the cable takes `adb` with it, and there is no shell, no
`dumpsys`-equivalent, nothing -- until the cable is back. Consequences that keep
biting:

- a discharge or standby-rate measurement has to write its data to `/data` (not
  `/tmp`, and not a `adb shell` pipe) and be read after the cable returns;
  `tools/powsample` (`powsample.c`, documented in `docs/POWER.md`) exists for
  exactly that: one CSV line per interval with the battery current, the level,
  the backlight, **both panel rails** and the `slcd_vsync` count;
- with the cable in, `suspend_if_idle()` refuses `mem` while **ADB is running**
  (`power: mem deferred: ADB is on with the cable plugged in`) -- by design, so
  a session does not die mid-test. Testing the "asleep on the charger" case
  therefore means turning ADB off in Developer options first, which ends the
  adb session;
- a plain charger with ADB off no longer blocks `mem` (changed 2026-10-24): the
  charge limit cannot be enforced on this board (no MP2731 node), so there was
  nothing to stay awake for. A cable carrying the card to a host, DAC mode or
  ADB still does.

## Where the player's own log goes

`[system] log_to_sd = 1` in `/data/device_config.ini` writes
`/mnt/sd_0/.local/sonix_player.log`; the launcher sends stdout and stderr to
`/dev/null` otherwise (`/proc/<pid>/fd/1 -> /dev/null`), so with the key off
there is no player log at all. The power path's lines are the ones to read for
a sleep test: `power: initialized (...)`, `power: screen off`, `power: wake
serial (us): before … unblank … settle … fb_begin … draw …`, `power: mem:
writing`, `power: mem: awake after N s`, `power: mem deferred: <reason>`.

## The device clock is not the host clock

Measured 2026-10-24: the host was at 12:20 MSK while the device reported
12:19 **CST** -- the same instant, but the device's timezone is UTC+8, i.e. five
hours behind the owner's wall clock (and its log timestamps are the device's
own). Do not correlate device log lines with host times; correlate them with
each other. The RTC alarm math is unaffected (it works in epoch seconds), but a
"12 h battery check" reads as a different hour than the one on the owner's
clock.

## The battery current sensor is not usable on this firmware

`/sys/class/power_supply/axp_battery/current_now` reports **200000 (uA) both
while charging and while discharging** -- it is the configured charge current,
not a measurement. The CW2015 gauge (`/sys/class/power_supply/battery`) exposes
`voltage_now`, `capacity`, `status` and `temp` only, no current. So a discharge
measurement on this device is limited to:

- the power **state** (rails, backlight, `slcd_vsync`, `/proc/stat`, per-thread
  ticks) -- `tools/powsample` records exactly these;
- `voltage_now`, which drifts ~10 mV per few minutes at idle, too coarse for a
  short window;
- `capacity`, whole percent, i.e. ~16 mAh with the 1600 mAh cell.

An honest mA number would need a meter in series with the battery, i.e. opening
the device. Do not promise one from adb.

## Telling a hard power-off from a reboot on the device

A player that "went off" is not necessarily a crash, and the difference decides where to look:

- `cat /sys/class/axp/axp_reg` after `echo 0x20 > ...` gives the power-on status. `0x01` means
  the **key** started it, i.e. the device was really off (a reboot by the launcher or a
  watchdog would show no key and a shorter uptime gap);
- a hard power-off leaves **no closing lines** in `/mnt/sd_0/.local/sonix_player.log` -- the
  last line is whatever ran before the supply went, so an event "at the same time" as the last
  line is not in the log at all;
- `uptime` plus the log's last timestamp separates "the device rebooted 10 minutes ago" from
  "the player restarted inside a running system" (the log then shows a new
  `power: initialized` line, the device keeps its uptime).

Measured on 2026-10-24: inserting a 4.4 mm plug killed the supply twice, and the log simply
stops.

## 4.4 mm plug insertion can cut the power (open, 2026-10-24)

Reproduced 3 times in one session, always on inserting the 4.4 mm Pentaconn plug: the device
loses power instantly (no reboot -- `REG[0x20]` afterwards says the power key started it, and
it must be switched on by hand), or the picture freezes when the player is killed by the
kernel's SIGHUP after the plug event. The **stock firmware does not do it**: the same plug,
3-4 insertions, clean (flashed `sonix-packer/v3_analog_original.upt`, md5s `35889275…` /
`1f54858d…`, then flashed the port back). It is not the cable and not the pack's protection.

Clean insertions happen too (5+ in the same session), so it is a race. Everything below was
ruled out: charge current held at 0 and charge voltage lowered to 4.0 V both still died, so it
is not the AXP BATFET opening; the pack sits at 4.4 V on stock as well (the driver sets
`REG[0x64]=0x5` at boot and the stock player never writes it).

**Catch it live.** The player's own log is useless for the last second: with `log_to_sd = 1`
the port pipes stdout/stderr through a thread that `fdatasync`s at most once a second
(`QUEUE_SYNC_MS` in `logging.c`), and a hard power cut keeps whatever was not synced. So:

```
# stop the supervisor first, or it reboots the device when the player exits
kill $(pidof sonix_launch); killall sonix_player
# SONIX_LOG makes the player write its log straight into that file (no relay thread)
adb shell 'sh -c "ulimit -s 1024; export MALLOC_ARENA_MAX=1 SONIX_LOG=/data/pl.log; \
    cd /; exec setsid /usr/bin/sonix_player" </dev/null >/dev/null 2>&1 &'
# and keep the flash caught up, so the tail survives the cut
adb push tools/...  # /data/syncloop.sh: while true; do sync; usleep 200000; done
adb shell 'setsid /data/syncloop.sh </dev/null >/dev/null 2>&1 &'
```

`setsid` is not optional either way: a player started as an ordinary background child of an
`adb shell` is killed by the kernel's SIGHUP when that shell exits, and the crash handler
records it as `*** sonix_player is being stopped: SIGHUP *** *** sent by pid 0 uid 0 ***` --
which reads like a bug and is not one. A plain reboot restores the normal setup (the init
script starts `sonix_launch` again).

**The diagnosis trial also failed to reproduce it**, which is itself a result: with the
player in a manual session, `SONIX_LOG` on `/data`, a 200 ms `sync` loop, the charge current
held at 0, music playing through 4.4 mm and the screen dark -- i.e. every condition of the
three failures -- four insertions went through cleanly. So the charge hold is **not** the
trigger, and neither is the state the device was in when it died. What the failures do share
is a **time window**: all three fell inside ~40 minutes (13:45-14:25), with a dozen clean
insertions before and after. That points at something that comes and goes (temperature, the
pack at 4.41 V settling, a stale driver state after the day's many reboots) rather than at the
plug.

The device was returned to the normal setup (`log_to_sd = 1`, `sonix_launch` supervising) so
that the next occurrence leaves the card log. Expect the last second to be missing from it.

What to look for when it happens: the last `set output to`, `jack changed`,
`PCM open`, and the `kernel:` lines the port relays (the codec's `hbc2500_hw_enable`,
`hbc3000 id code`, and `i2c i2c-1: transfer error, ABORT`). The I2C aborts appear on clean
insertions too, so they are only a lead when a *new* kind of line shows up next to them.

## SSH on the device: present in the image, started by nothing

`/bin/sshd` (OpenSSH_7.1p1, MIPS32r2) ships in the stock rootfs together with
`/etc/ssh/sshd_config`, host keys and `usr/libexec/sftp-server`; no `etc/init.d` script starts it.
It runs as root with `-o UsePrivilegeSeparation=no` (there is no `/var/empty`, and the rootfs is
full, so creating one is not free). Password login needs
`-o PermitRootLogin=yes -o PermitEmptyPasswords=yes`: `/etc/shadow` has `root::`, and the default
`PermitRootLogin prohibit-password` refuses it. `setsid` on this BusyBox is
`setsid [-c] PROG` -- getopt permutes, so `setsid /bin/sshd -p 22` is parsed as *setsid* options and
fails; sshd daemonizes on its own, so call it directly.

Transport without a cable: Wi-Fi (`wlan0`, `wpa_supplicant` from `/usr/bin/wifi_on.sh`) or
`adb forward tcp:2222 tcp:22`. Wi-Fi power save defaults to **on** and that is what makes the link
look broken: RTT 45-210 ms and whole pings lost at -38 dBm; `iw dev wlan0 set power_save off` takes
it to 6-9 ms. Do not conclude "Wi-Fi flaky" before checking that.

The port's own power policy will kill an SSH session: `wifi_wanted()` in `power.c` does not know
about sshd, so ~60 s after the screen goes dark and the radios fall idle, `park_wifi_now()` runs
`wifi_set_enabled_transient(false)`. Something in `wifi_in_use()` (Wi-Fi transfer, DLNA, AirPlay,
SonixLink, a stream, a cache download) has to be on to keep the link.

## Two battery gauges, and the player reads the wrong one

`/sys/class/power_supply/axp_battery` is the AXP2101's own fuel gauge (i2c 0x34, SOC in REG[0xa4]),
`/sys/class/power_supply/battery` is the CW2015 (i2c 0x62, `capacity` + `voltage_now` only).
`scan_power_supplies()` (`src/system/device/system.c`) takes the first `type == Battery` node that
reports a capacity above zero, and readdir order puts `axp_battery` first -- so the icon shows the
AXP SOC. Measured 2026-10-25: AXP says 100 % (REG[0xa4]=0x64) at VBAT 4.129 V while the CW2015 says
87 %. The AXP's model is the vendor's fixed `axp2101_model[128]` table in `vendor-drivers/axp2101.c`
and the board charges to 4.40 V (REG[0x64]=0x5) against a 4350 mV design maximum; the chip's own
time-to-empty reads 83 min (REG[0xa6..0xa7]=0x0053) while claiming 100 %, i.e. the model is not this
pack's. The real level for anything battery-related is `cat /sys/class/power_supply/battery/capacity`.

Fixed 2026-10-25: the gauge is named on the board instead of guessed -- `battery_supply`
in `sysinfo_model_t` (`board.h`, `"battery"` on this board), honoured first in
`scan_power_supplies()` and even at 0 %, with the old walk as the fallback for boards that
name none. Charging status is still taken from every battery node, so `axp_battery` keeps
reporting `Charging`.

`printk` timestamps stop during suspend while `/proc/uptime` does not, so the gap between the last
`dmesg` timestamp and `/proc/uptime` is the accumulated `mem` time -- the cheap way to tell whether
the device actually slept.

## The player dies outright with the panel dark (open, 2026-10-25)

Symptom, in the owner's words: the panel is off, music plays, the music stops abruptly, the power
key does nothing, the LED stays lit (yellow); only a long hold of the power button and a fresh
start bring it back. Twice today: `16:40:32` and `18:44:59`, both while playing with the panel
dark, the second one after a track change.

What the log shows and what it does not. The player's log ends on an ordinary ten-second audio
statistics line; there is no `clock: writing ... before shutdown`, no `kernel: the kernel failed
under the player` (the oops path in `logging.c` would have caught a die() report), no
`watchdog: UI thread has not run`. So nothing in the player noticed: the whole SoC stops, and
`kernel/panic` = 3 plus no pstore/ramoops/`last_kmsg` means a reset leaves no trace at all.

The one stall the player did catch, `14:01:38` the same day, names the mechanism worth chasing:

```
watchdog: UI thread has not run for 5 s ... tid 152 (card supervisor) state=D wchan=sleep_on_buffer
                                          tid 191 (queue writer)     state=D wchan=sleep_on_page
watchdog: UI recovered after ~8 s
jzmmc_v1.2.0: timeout 3000ms op:25 w sz:524288 ... blks:20/1024
```

Writes to `mmcblk0` do not complete inside the driver's 3 s timeout -- not even 13 KB ones -- so the
task ends up uninterruptible on the card, and everything that waits on it (the UI included) stops.
Free memory sits at **0.8-1.0 MB of 57 MB** (`Mlocked` 7.9 MB, `Active(anon)` 17 MB), so almost
every allocation needs direct reclaim, and reclaim of file pages has to go through that same card.
That is the working hypothesis: a card that stalls under writeback, at a free-memory level with no
slack, hangs the kernel somewhere that prints nothing.

The card itself is not healthy: at the `18:45` boot the FAT layer said `Volume was not properly
unmounted`, then `fat_free_clusters: deleting FAT entry beyond EOF`, then
`Filesystem has been set read-only` nine seconds in. With the filesystem read-only the player keeps
writing its log into the page cache: the file reads up to the current second while its mtime and
size stop at the moment of the remount, and a power cycle takes all of it. **Pull the log before
touching the power button** -- that is how the `18:44` tail was saved; otherwise it is gone with the
cache.

Diagnostics now in place (2026-10-25), all on `/data` because the card cannot be trusted with them:

- `/etc/init.d/S92_03_start_music_player` is hand-patched (stock copy next to it as `.stock`):
  `SONIX_LOG=/data/sonix_player.log` before the player starts, and `/data/diag_start.sh` first.
- `/data/diag_start.sh` rotates `probe.log` / `sonix_player.log` of the run that just ended into
  `*.prev.log` (the player opens `SONIX_LOG` with `"we"`, i.e. truncating, so without the rotation a
  hard reset would cost the previous boot's tail) and starts the probe.
- `/data/diag_probe.sh` samples once a second: MemFree/Cached/Slab/Dirty, `allocstall`,
  `/sys/block/mmcblk0/stat`, load, and once a minute every player thread with its state and wchan
  plus the mmc interrupt counters. It tails itself to 4 MB and refuses to start twice.
- `/data/diag_capture.sh` is for the moment it hangs: per-thread stacks, meminfo, vmstat, mmc and
  interrupt counters, dmesg, then `echo w >/proc/sysrq-trigger` (sysrq is 1 on this build,
  `CONFIG_STACKTRACE` works, so `/proc/<pid>/task/*/stack` is readable). Run it **before** the
  power button: `adb shell /data/diag_capture.sh`.

Two things not to conclude. `panel_blank_now()`/`suspend_if_idle()` are not the trigger while music
plays: `power.c` keeps `g_mem_active_ms` fresh on every tick with `playing`, so the idle path never
runs, and no such suspend is in the log either. And the `i2c-1` `ADDR_NOACK` bursts (AK4493 + sau)
are the DAC being unpowered at boot and after resume, not a fault.

### Three traps met while putting that in place (same day)

1. **A backup in `/etc/init.d` is a boot script.** `rcS` runs `/etc/init.d/S??*`, so
   `S92_03_start_music_player.stock` -- the copy made before hand-patching -- matched the glob and ran
   too. Two `sonix_launch`, two `sonix_player`, one environment: the second instance could not open
   `hw:1,0` (the first held it), fell back to `hw:0,0`, wrote `database is locked` into the library,
   and drew into the same framebuffer as the first -- on the glass that reads as the interface
   coming apart. The stock copy now lives in `/data/init_backup/`. Nothing under `/etc/init.d` may
   start with `S` unless it is meant to run.
2. **A sampler must not `sync`.** The first version of the probe synced every ten seconds to make
   its own lines durable. That dragged every dirty page of the system -- the library database's
   included -- out to the SD card on the probe's rhythm: the card went to 78% busy
   (`ms_writing` 287 s over 370 s of uptime, 266 ms per write), `jzmmc` started timing out at 3 s,
   the player printed `database is locked` and tracks aborted on open. With the sync removed the
   same counters read 7 ms per write. A few hundred bytes on ubifs is nothing; ubifs commits on its
   own, and the last seconds before a hang are what `/proc` state is for.
3. **A pid file survives a reboot and pids get reused.** The probe's "already running" guard kept
   the number from the previous boot, found it taken after the restart, and stayed off for the whole
   boot. The guard now checks that `/proc/<pid>/cmdline` is really another probe.

Also: `diag_start.sh` rotates the live log, so it must only move files with the player down --
run by hand while music plays it takes `sonix_player.log` out of the namespace and the player keeps
writing into a deleted inode.

State after the fixes: one `sonix_player`, audio on `hw:1,0`, card writes ~7 ms each, the probe
running without `sync`, the player's log on `/data/sonix_player.log`.

## What the sound card actually receives (measured 2026-10-26)

`tools/pcmtap.c` (preload, dumps the PCM frames a player hands the card) settled
what no log could:

- Both firmware players deliver the file **bit-identically** on the jack route:
  the port through `hw:1,0`, the stock through `pcmC1D0p` (4.4 mm plugged). No
  resample, no dither, no attenuation.
- The port is bit-identical on the **optical** route too (`hw:0,0`, nothing
  plugged). The stock is not: its card-0 node (`SA SPDIF Dummy`) takes
  uniformly-random bytes -- not audio -- and the audible path there goes through
  the vendor `/dev/sa_hgl_dma`, which takes no `write()`, no `mmap` and no
  per-period ioctl (its buffer is filled by plain stores). Plug a jack and the
  stock is ordinary again on card 1.
- The stock player never uses alsa-lib for playback: it opens
  `/dev/snd/pcmC%dD%dp` itself (`openat64`) and drives it with ioctls, so a
  preload must hook `ioctl` (`type == 'A'`, `nr 0x50` = WRITEI_FRAMES) -- hooking
  `snd_pcm_writei` alone sees nothing on stock.
- Volume never appears in the samples on the jack route (the AK4493 holds the
  level), so a capture at whatever volume was set is still the file. The port's
  `swvolume` runs on the USB-C port only.
- Frame size is `period_bytes / period_size`, never the format mask: on this
  kernel the mask reports the same bit for a 16-bit and a 24-bit stream, and
  `/proc/asound` has no `hw_params`. `struct snd_pcm_hw_params` is **604** bytes
  here -- `snd_interval` packs flags into bit fields, so intervals are 12 bytes.
- The stock `hiby_player.sh` reboots the device when the player exits: kill the
  `.sh` (pid of the wrapper) before killing the player. The `azbar` image is
  stock + `/etc/init.d/S98adb_debug`, which only keeps adb up while
  `/mnt/sd_0/enable_adb` exists.

## Three facts that cost an afternoon each

- **The kernel has no inotify.** `inotify_init()` and `inotify_init1()` both answer `ENOSYS` on the
  device; `/proc/sys/fs/inotify` does not exist (`CONFIG_INOTIFY_USER` is off). Anything that waits
  for a file to appear has to poll, so make it a `stat`/`access` of one name and never an `open` of
  the card. Measured 2026-10-25 with a throwaway probe.
- **`SET_SLEEP` does not touch the backlight class.** The vendor panel power path gates the LCD
  clocks and the rails and leaves `/sys/class/backlight/.../brightness` exactly where it was, so
  every place that powers the panel down -- `power_screen_off()`, `chargescreen`'s `dark()` -- has to
  write 0 itself. And `sysinfo_model_t.backlight_dir` is the **whole** path
  (`/sys/class/backlight/pwm-backlight.0`), as `main.c` composes its nodes; appending it to
  `/sys/class/backlight/` a second time fails silently and the screen just stays dark.
- **LVGL's tick is cached for a whole `lv_timer_handler()` pass** (main.c), so `lv_tick_elaps()` is
  always 0 inside a timer callback. Any cooperative slice ("work until N ms") has to use
  `ui_tick_ms_raw()` from `system/core/utils.h`, or it never yields.
- **The log lives in a queue in the player, so `sync(2)` does not save it.** `logging.c` hands
  printed bytes to a 64 KB ring and a `logwriter` thread writes and `fdatasync`s them; the shutdown,
  restart and `mem` paths call `logging_flush()` (bounded 1.5 s) for that reason. `logging_sync()`
  is the watchdog's write-through and costs nothing when nothing was printed.
- **The log file is reopened when the path's inode changes** (`sync_card()` →
  `log_reopen_if_replaced()`), so rotating it with the player up is safe now: at most the ~1 s of
  lines written before the notice goes into the old, renamed file. Replacing it more often than
  that will still lose those lines.
- **A 56 MB `adb push` to the card can wedge `jzmmc`**: `timeout 3000ms op:25 w sz:12288`, then
  `/dev/mmcblk0` disappears from `/proc/partitions` and `/mnt/sd_0` turns into an empty directory on
  the rootfs (a push "succeeding" there would fill a 100 %-full rootfs). Stop the player first
  (`killall sonix_launch`, then `killall sonix_player`), push, verify `md5sum` on the device at once,
  and reboot to get the card probed again.
- The log's stamp is a record of its own in the queue, so a line can start without one when the file
  is replaced under it, and two threads printing at once used to interleave stamps (`line_lock` now
  keeps a line's records adjacent). Cosmetic, but it is why a rotated log may open with a bare line.

## Wake from `mem`: only the power key is a wake source (measured from the stock kernel)

`power.c` does not decide this. The stock kernel's `gpio_keys` table has `wakeup = 1` on the power
entry only, and `gpio_keys_suspend` calls `irq_set_irq_wake` only for buttons with that field set;
`gpio_suspend_set` then masks every pin not in `wake_map`, so a play press in `mem` raises no bank
IRQ at all and the event never arrives after the resume.

The table (decompressed kernel, base `0x80010000`, stride 0x2c, file offset = virt − 0x80010000):

| key | code | gpio | wakeup field |
|---|---|---|---|
| play | 164 | 99 = PD(3) | VA `0x8064cbac` |
| next | 163 | 88 = PC(24) | `0x8064cbd8` |
| prev | 165 | 60 = PB(28) | `0x8064cc04` |
| power | 116 | 63 = PB(31) | `0x8064cc30` = 1 |
| vol+ | 115 | 35 = PB(3) | `0x8064cc5c` |
| vol− | 114 | 32 = PB(0) | `0x8064cc88` |

Table starts at VA `0x8064cb98`, `gpio_keys_platform_data` at `0x8064cca0` (name
`ingenic-v3_analog`). Only one copy, one reference. Symbols: decode `kallsyms` at
`0x5739f0`/`0x588900`/`0x58890c` and pair `names[i]` with `addresses[i-4]` — without the 4-entry
shift every symbol lands on its neighbour (`jzfb_set_par` reads as `jzfb_open`).

The SoC side is ready: `setup_gpio_irq` wake-enables all four banks, so a patched `wakeup` word for
a bank-B/C/D button is enough — only the PD bank surviving `mem` with its pull-up is unverified.
`gzip -9 -n` of the patched image is 2166 bytes smaller than stock, so the packer's size limit
holds. The player needs no change: with the screen dark a play press only calls
`power_notify_activity()` and `gui_notify_key(PLAY_PAUSE)`, and `suspend_to_ram()` re-blanks the
panel after a resume with `!g_screen_on`.

## Audio chain (vendor spec sheet, 2026-10-26)

2x AK4493SEQ, one per channel (dual mono, fully separated L/R); LPF 2x OPA1652, output
buffers 4x OPA1688. 3.5 mm SE 2 Vrms / 330 mW@32R, 4.4 mm BAL 4 Vrms / 610 mW@32R,
SNR 124 dB, THD+N 0.0008 % (SE) / 0.0005 % (BAL), output impedance 0.29 R (SE) / 0.92 R (BAL).
High/low gain switch; the 3.5 mm jack is also line-out and mini-Toslink.
The firmware runs **HiBy OS** (licensed), so MSEB, HiByLink, AirPlay/DLNA and the HiBy player
DSP are the same family as on HiBy's own DAPs — the port replaces the player, not the OS stack.
Not in the docs: the clocking scheme (single XO vs per-family) is still unknown.

## The packer packs `sonix-packer/sonix_player`, not the one you just built

`SKIP_PLAYER_BUILD=1` skips `build_player()`, and `build_player()` is the only
thing that copies `sonix-player/sonix_player` next to the packer. The copy in
`sonix-packer/` is a snapshot from whenever the last full run happened, so a
`SKIP_PLAYER_BUILD=1` run after a player build silently packs the old binary
into a new rootfs (2026-10-28: `c066e453` image carried the Oct 25 player).
Run `./v3_analog_packer.sh` without the flag -- its own build is a no-op when
nothing changed -- and check that
`md5sum sonix_player ../sonix-player/sonix_player build/verify/SYSTEM/usr/bin/sonix_player`
agree before flashing.

## A scan holds the device out of `mem` (verified on the device 2026-10-29)

`suspend_if_idle()` refuses with `power: mem deferred: a scan is writing to the card` while
`library_scan_running()` or `audiobookdb_scan_running()` is true, and the check sits **before**
the cable check so a bench session with adb attached still names the scan. The standby countdown
is restarted on every tick while a scan runs (`g_mem_active_ms` in the tick), so the sixty
seconds begin when the scan ends. The owner reproduced it on the device with a full scan and the
screen dark: no `power: mem: writing` until the scan finished. The log line now reads
`power: initialized (... mem=on/60s ...)`; it said `mem=TEST` when standby was on.

## Pulling the card mid-scan: the card suffers, and so does the index (measured 2026-10-29)

Pulling the card while a scan writes cost the card's FAT (`FAT-fs (mmcblk0p1): error,
fat_get_cluster: invalid cluster chain` -> `Filesystem has been set read-only`, at the pull and
on every boot after; the device cannot repair vfat, `fsck.vfat -a` on a PC can, and it reclaimed
104 MB of orphaned clusters), a hot `library.db-journal` (truncated by that fsck; SQLite then
opens the file as it was -- 3262 rows, `PRAGMA integrity_check` ok).

On the reverted scan logic the library itself is not protected: the wipe happens before the
walk, so an interrupted run leaves only what it had committed. Do not pull the card during a
scan; if it happens, fsck the card before trusting the library, and expect a rescan.

## Flashing: verify the name recovery will read, not the one you wrote (2026-10-29)

The image must be at `<card>/v3_analog.upt`. On this card a rename may not survive the reboot that
follows the trigger: `mv v3_analog.new.upt v3_analog.upt` looked right (`ls` showed the new file
under the final name), recovery then read the **old** `v3_analog.upt`, and after the boot the two
names were back as they were — the update flashed the previous build and `build_version` in
`system-info.json` still named the old player, which is the only sign. Do `rm` of the old name,
`mv`, `sync`, then `md5sum` **of the final name** immediately before
`echo recovery > /proc/jz/reset/reset`, and compare it with the packer's output.

A 56 MB push to the card can also wedge `jzmmc` (`/mnt/sd_0` empties, `dmesg` shows traces); a
reboot brings the card back and the same push usually goes through on the second try. Stop the
player first (`killall sonix_launch; killall sonix_player`), push under a temporary name,
`md5sum` it on the device, then move it into place.

## Replacing the player on the device: `adb reboot` does not work here (2026-10-29)
`adb reboot` answers `reboot failed: Bad address` on this adbd; `adb shell 'sync; reboot'` does
reboot (uptime resets, init starts `sonix_launch` again). If the launcher was killed and the
reboot did not happen, the device stays up with no player: start it with
`adb shell 'setsid /usr/bin/sonix_player.sh </dev/null >/dev/null 2>&1 &'` — but a real reboot is
better, because a hand-started player inherits the adb shell's environment (`cwd=/`, no
`ulimit`/`MALLOC_ARENA_MAX` from the init script unless the script itself sets them).

`/data` had 25 MB free and `/` 5.7 MB free after the 2026-10-29 deploy, with `/data` otherwise
empty — the diag scripts and logs described in the older notes are not on this unit.

## The scan is upstream's, and it stays that way (2026-10-29)

The scan was reworked in this session -- a sweep instead of the wipe, per-file
`forget_file()`, folder marks that survive, logging of skips -- and then **reverted in full**
after measuring it. Kept from that work: only the `mem` protection (below).

What the code does (upstream 1.3.0, unchanged):

- `full_scan_run()` runs `DELETE FROM MEDIA_TABLE/ALBUM_TABLE/.../FOLDER_TABLE/CUE_STATE`
  **before** `scan_directory()`, then `BEGIN`, walks, `COMMIT`. A cancel, a power cut or a
  failed `COMMIT` therefore leaves the partial index as the library, and a card pulled
  mid-scan loses what was not written yet. That is the original behaviour and it is
  deliberate: the alternative cost time on every scan.
- rows are committed every 50 (`SCAN_COMMIT_EVERY`); a failed `INSERT` used to be printed and
  counted anyway and the folder was still marked, which is how a gap became permanent. The
  rework fixed that; it is gone with the rework, so the risk is back.
- no library ceiling and no `LIMIT`: "All tracks" is `SELECT rowid, sortkey FROM MEDIA_TABLE
  ORDER BY sortkey`, and the count is `COUNT(*)` of the same table.
- the folder subset filter is `scan_folders.txt` in the player's user-data dir, not on the
  card; top-level folders not ticked are skipped and loose root files are dropped. A complete
  run with a subset produces the subset index.

**Why it was reverted -- the measurement** (same card, same 3262 files, same database):

| build | scan |
|---|---|
| upstream logic (`/data/sonix_player.prev`) | 17:32:34 -> 17:34:15, **101 s** |
| rework | 17:28:22 -> 17:30:50, **148 s** |
| rework + no per-file delete in a full scan | 17:36:52 -> 17:39:0x, **~130 s** |

The per-file `forget_file()` (four `DELETE`s inside the transaction) is most of the difference;
the rest is inserting into a populated table and the 3262-row sweep at the end. The rework was
bought for a report ("400 of 13000 tracks") that could not be reproduced on this card and has no
confirmed mechanism, so the scan went back to upstream's and only the `mem` rule stayed.

**What is still worth knowing about scanning** (measured, unchanged behaviour): no per-file cap,
no depth problem at 3262 files; the card is the cost (about 31 ms per file, 25-32 tracks/s);
a scan holds the standby off (below); `dr_flac` opens FLAC in strict mode, so a file whose first
block is not STREAMINFO/34 is indexed but will not play (`decode.c`, `dr_flac.h`).

## Streaming keys: the port needs no `streaming-keys.bin` (2026-10-29)

The sealed-key machinery in `streamkeys.h:20-40` / `tools/seal_streamkeys.py` /
`Makefile:286-306` is inherited from the Blaze design; this port never shipped a
`.bin` and does not need one:

- **Qobuz** derives its application id and secret at run time from
  `play.qobuz.com` (`qobuzkey.h`, `qobuzkey.c`) and caches them in
  `<card>/sonix/streaming-session.json`. The file is ours: it arrived in
  `db3cd6d` and does not exist upstream (`raw.githubusercontent.com/.../qobuzkey.c`
  answers 404).
- **Tidal** carries the public tidalapi client pair, base64-wrapped in
  `tidal.c:99-105`.
- Only **Podcast Index** and **Last.fm** still read `streamkeys_*`, and they also
  accept a plain `streaming-keys.ini` beside where the `.bin` would be
  (`streamkeys.h:40`). Without it those two services disable themselves and say
  so.

So "no `streaming-keys.bin`" disables two optional services, not streaming.
`README.md:196-208` and `docs/BUILD.md` §7 already say this correctly.

## Never commit the patched kernel (2026-10-29)

`patch/v3-panel-blank/patch_kernel.py` writes a patched **HiBy** kernel image. HiBy never
published that kernel's source, so the output is their code with our bytes in it and must stay
out of git (`patch/v3-panel-blank/UIMAGE.BIN` is in `.gitignore`, and
`sonix-packer/kernel/UIMAGE.BIN` always was). Build it locally from the vendor `.upt`; the md5s
of the current output are recorded in that directory's README and in `docs/KERNEL.md`. The
upstream project's `sonix-packer/kernel/xImage-R1/R3PII` are different: those are built from
published sources, so they stay tracked.

## `one_boot_logo` is inert on this tree

`sysinfo_model_t.one_boot_logo` is declared (sysinfo.h:100) and set false
(board.h:86) but read by nothing; the only gate of the whole boot-logo path is
`boot_logo_flash` (`bootlogo_board_supports()`, bootlogo.c:57-60). README.md:95
cites `one_boot_logo` as the reason the port does not write the logo, and says
the picture comes from a `logo` partition, which no table in the repo shows --
V3-ANALOG.md contradicts itself on the source (`:522` bootloader, `:676` code
comment says kernel/initramfs).

## Wi-Fi transfer: the stock CGIs check a path by prefix (2026-10-30)

Read-only listing worked and every write did not: `upload.cgi`, `create.cgi`,
`move.cgi` and `delete.cgi` compare the path they are sent against four strings
compiled into them -- `/mnt/sd_0/`, `mnt/sd_1/`, `/mnt/udisk_0/`,
`mnt/udisk_1/` (`.data 0x41a400` holds pointers to `.rodata 0x409f00` and
friends) -- with a function that is `for each s: if (strcmp(s, path) <= 0)
return 1`. That is a prefix test, not a resolution: `/data/mnt/sd_0/...` sorts
after all four and is rejected, and `/var/log/cgic.log` says so
(`(W) DELETE: Invalid path /data/mnt/sd_0/FSCK0000.REC`). `download.cgi` checks
nothing, and `sonix-list` is ours, which is why reads looked fine.

So the page speaks `/mnt/sd_0/` (`web/index.html`, `CARD`), `wifitransfer.c`'s
`CGI_CARD_ROOT` is `/mnt/sd_0` so the bind mount lands on a name they accept,
and `webcgi.c` accepts the four `/mnt` names plus `/data/mnt` for an older page.
Permissions, ownership and the mount flags were never the problem: the card is
`rw` and both the player and thttpd run as root.

`webpage.h` and `web/build/index.html` are generated: after any `web/` change
run `python3 sonix-player/tools/web_to_c.py` or the binary keeps serving the old
page.

## medialist row windowing must go through row_at_y()

`src/gui/library/medialist.c` binds a pool of 12 rows over the viewport. The
band is derived from the scroll offset, and on one album's tracks the rows sit
`head_height` below the top of the page (plus a `DISC_HEAD_PITCH` per disc
heading), so `scroll / ROW_PITCH` overshoots by up to five rows: the rows the
viewport opens on were bound to nothing and hidden, and a scrolled album showed
its tracks only on the lower half of the screen. `band_first()`,
`window_update_impl()`'s `visible_first/last` and `rest_cb()`'s `visible_last`
all now use `row_at_y()`, the inverse of `row_y()`. Any new code that turns a
scroll offset into a row index has to do the same.

Reproducing it needs care: `band_first()` clamps to `count - ROW_POOL`, so an
album of 12 tracks or fewer (and any list scrolled to its very end) binds every
row whatever the arithmetic says. Use a record with more than 12 tracks and a
small drag that lands mid-list.

The host simulator only indexes the card if `/mnt/sd_0` exists and is writable:
without it the log says `storage: /mnt/sd_0 is READ-ONLY`, the library holds 0
tracks and every list is empty. `SONIX_SD_ROOT` alone is not enough.

Killing a simulator by name: `pgrep -f 'sonix_player_hos[t]$'` also matches the
shell whose command line *ends* with the binary name (e.g. a trailing
`ls -l sonix_player_host`), so the kill takes the shell with it. Keep the
pattern and the rest of the command line apart.

## AirPlay: the stock binaries are in /sbin on this device (2026-11-02)

`airplay.c` used to answer `airplay_available()` from three hardcoded `/usr/bin` paths.
The V3's rootfs carries `shairport`, `shairport_on.sh` and `shairport_off.sh` in **/sbin**,
and `/usr/bin` has only `shairport_on.sh` -- put there by the shared BLAZE assets, with no
`shairport` beside it. So the page said "not available on this firmware" on a device that has
the whole mechanism, because `sys_server` starts it from `/sbin/shairport_on.sh` regardless of
what the player thinks. The check now probes `/sbin` first, then `/usr/bin`, per file.

With that fixed the receiver comes up as the stock one does: `shairport -a TempoTec%V3 -o ot
-M /tmp -b 160`, both `/var/run/airplay_*` sockets created by the player before the request,
and the advertisement on the LAN is `B7B0B0B9E889@TempoTec V3._raop._tcp.local` (checked with a
hand-rolled mDNS query: PTR `_raop._tcp.local`, A `buildroot.local -> device ip`). It is
**RAOP only** -- no `_airplay._tcp`, so this is legacy AirPlay audio, not AirPlay 2.

## DLNA: dmrd's sockets live where its working directory is (2026-11-02)

`dmrd` opens `dmr_streamer` and `dmr_control` **relative to its cwd** -- bare names in the
binary, no `/data` prefix -- and `sys_server`, started from init without a `cd`, leaves it in
`/`. So on this device the renderer's side of the pair is `/dmr_control` and `/dmr_streamer`,
while `dlna.c` bound and connected to `/data/dmr_*`. The result was a renderer that appears in
the network and plays nothing: dmrd never connects to a listener at `/data/dmr_streamer`, and
the `exit` sent on switch-off goes into a socket nobody reads, so `dmrd` processes accumulate
(three were running). `dlna.c` now binds a listener in **both** `/data` and `/` and sends
control messages to whichever accepts; verified on the device -- both sockets present, one
`dmrd`, casting plays.

## Building on this machine when the docker images cannot be pulled (2026-11-02)

`tempotec-player-build:latest` here is **Debian 12, glibc 2.36**, while the MIPS toolchain in
`~/Projects/own/tempotec/tempotec-v3/toolchain/rockbox-toolchain` is linked against glibc 2.38,
so every compile in that image dies with `version GLIBC_2.38 not found`. Rebuilding the image
from `sonix-player/docker/Dockerfile` needs `ubuntu:24.04`, which is not local and cannot be
pulled here. Two things make the host build work instead:

- `ROCKBOX_TOOLCHAIN_DIR=<abs path> make target -j<n>` in `sonix-player/` (host glibc 2.44); the
  tree's `rockbox-toolchain` is a **symlink outside the repository**, so a container would not
  see it unless that path is mounted too.
- `-v path:path:ro` on this docker (29.9.2) produced a container where the path does not exist;
  `--mount type=bind,src=...,dst=...,readonly` works. Worth reaching for `--mount` when a mount
  seems to vanish.

Packing is unaffected: `SKIP_PLAYER_BUILD=1 ./v3_analog_packer.sh` uses the local
`tempotec-fw-tools:latest` and touches no network.

## Verifying AirPlay without an Apple device (2026-11-02)

`pyatv`/`atvremote` is no help: it discovers `_airplay._tcp` only, and this receiver is RAOP-only
(`_raop._tcp`, advertised as `B7B0B0B9E889@TempoTec V3`), so `scan` finds nothing even with
`--scan-hosts <ip> --scan-protocols raop`, and `--protocol` accepts only `dmap`/`mrp`.

What does work is feeding the player's own half: the AirPlay side of the port takes raw
44.1 kHz/16-bit/stereo PCM on `/var/run/airplay_socket_server` and one message per connection on
`/var/run/airplay_meta_server` (`AIRPLAY:CONNECT`, `AIRPLAY:TITLE:9:Test tone`, `AIRPLAY:ARTIST:...`;
the number is the payload length). A ~20-line static MIPS client (`socket/connect/write` from
stdin, built with the tree's `mipsel-rockbox-linux-gnu-gcc -static`) plus
`ffmpeg ... -f s16le -ac 2 -ar 44100` is enough, and the tone is audible on the DAC -- verified
2026-11-02.

Two traps. `pcm_worker()` accepts **one** client and keeps it for the whole session, which is
shairport's own behaviour ("it connects once, in init()"); a second writer sits in the backlog and
blocks as soon as the socket buffer fills, which looks like the player hanging. So `killall
shairport` first, then inject -- and afterwards toggle AirPlay off/on to get `shairport` back under
`sys_server`'s control. And `nc` is not in the rootfs, and a shell redirection onto a UNIX socket
path does not work anyway (`open()` on a socket gives ENXIO), hence the small C client.

## /proc/meminfo on this kernel has no MemAvailable (2026-11-02)

The stock kernel is 3.10.14, and `MemAvailable` is a 3.14 addition: the line simply is not
there. Every reader that parsed only that line therefore got 0 or -1 -- `cover: 0 KB free` in the
scan log, `MemAvailable -1 kB` in the audio health line, an empty RAM card on the processes
page -- numbers that read like a device in trouble and were only a missing key.

`src/system/device/meminfo.{c,h}` now holds the one parser, with two entry points on purpose:
`meminfo_kb(key)` is the honest single value (what a *sizing* decision wants, keeps its own
floor), `meminfo_available_kb()` is MemAvailable or the `MemFree + Buffers + Cached` estimate for
anything that *reports* memory. Do not hand the estimate to the cover decode budget: it is mostly
page cache, the device has 56 MB and no swap, and evicting cache under one large allocation is
how the playback thread stalls -- `cover.c` stays on `meminfo_kb("MemAvailable")` (0 here, the
2 MB floor) on purpose, and says so.

`main.c`'s two dumps used to ask for `MemAvailable:` too and never matched; they now print
`MemFree`/`Buffers`/`Cached` instead.

## Hidden networks and the resolver's addresses (2026-11-05)

Two gaps the stock page has had since the Blaze port, both now in `main`.

**A network that does not broadcast its name was unreachable, twice over.** `wifi.c` filtered
hidden scan results out of the list (`ssid_is_hidden()`, deliberately: an entry with no name has
nothing to tap), and nothing ever set `scan_ssid=1`, so even a profile created by hand could not
have associated -- wpa_supplicant only matches beacons it hears and probes for a name it was told
to probe for. `connect_direct()` now sets `scan_ssid 1` on both paths: when it creates a profile,
and when it re-selects a saved one (a profile saved before this carries `scan_ssid=0` in
`wpa_supplicant.conf`, and `save_config` writes the repair back). Harmless for a broadcasting
network, which is why it is unconditional -- the same conclusion Compas OS reached.

The UI is a row, not a list entry: "Hidden network" above the found networks opens the shared
text-entry page in `src/gui/wireless/wifinet.c` (name, then passphrase, then the ordinary
`wifi_connect()`; the passphrase page of a *visible* network still lives in `wifisettings.c`).
The scan filter stays: a hidden network already saved shows up through `list_networks` anyway,
because that path has the name the user typed.

**DNS.** `src/system/net/netdns.c` keeps `[net] dns1/dns2` in `device_config.ini` and rewrites
`/etc/resolv.conf`: the two addresses at the top, every other line copied through untouched.
That split is what makes it survive a reconnect -- udhcpc's `default.script` never truncates the
file, it only strips its own `nameserver ... # wlan0` lines and appends them again at the end, so
ours stay first and the resolver's order keeps them. `http.c` already re-reads the file when it
moves (`dns_follow_resolv_conf()`), so no restart is needed. Applied after every lease in the
connect path **and** in `wifi_init()`: a radio that comes up at boot associates on its own and
takes its lease from the init scripts, never through the connect path.

`/etc/resolv.conf` is a plain file on this rootfs (`rcS` remounts `/` rw), but it may be a symlink
into `/tmp` on other HiBy boards -- the file is written through, never replaced by rename. Under
`HOST_BUILD` the path is `/tmp/sonix/data/resolv.conf`: without that, running the simulator would
rewrite the developer's own resolver.

Strings: `tools/lang_wifi_net.py` adds the nine tags to all twelve `.ini` files under
`sonix-packer/assets/BLAZE/usr/resource/sonix/language/` (a tag with no line is displayed as the
tag itself, see `lang.h`). The translations for Čeština/Chinese/Deutsch/Español/Français/
Italiano/Japanese/Nederlands/Polski/Português/Russian went in with it; that script is the place to
fix them, and re-running it is a no-op once the keys are there.

Verified in the simulator: the row opens the entry page, the passphrase page wears the name,
an address that is not an address keeps the page up with a toast, saving writes the file and
clearing a slot falls back to the DHCP-provided address. Boot-time apply checked by seeding
`[net]` in the simulator's config: `9.9.9.9` and `1.1.1.1` land above the `# wlan0` lines.

**On the device (2026-11-05), with `tools/touchinj` driving the interface.** A hidden network
entered through the page produced `scan_ssid=1` in `/data/wpa_supplicant.conf` and a connect
through the ordinary path; a profile saved before this (`scan_ssid=0` in `get_network`) was
repaired to 1 by tapping its row. An address typed into the DNS page landed in
`/etc/resolv.conf` above the lease's own line, and `nslookup` answered from it
(`Server: 8.8.4.4`); clearing the override through the config left only the `# wlan0` line. Two
things this cost:

* **Switching to the screen that is already up is not a no-op.** The hidden-network flow asks
  two questions on one page, and the second `switch_screen(entry_screen)` left the page visible,
  focused and completely dead to touch (back arrow included). `wifinet.c` now switches only
  when `lv_screen_active()` is not that screen.
* **`settingsrow_page()` does not scroll, and the Wi-Fi page is taller than 480 px** once the
  switch, the current network, the list and a heading are on it. Two DNS rows at the bottom were
  off the glass and unreachable. The addresses are a page of their own now, opened from a single
  row placed directly under the switch.

Device quirks worth remembering: the panel reports protocol-A touches (no `ABS_MT_SLOT`, no
`ABS_X/ABS_Y`), so `touchinj` sends `TRACKING_ID`/`POSITION_X/Y`/`TOUCH_MAJOR`; a player started
from an `adb shell` dies with the shell unless it is `nohup setsid`, and a dead player looks
exactly like a live one whose touches are ignored (the framebuffer keeps the last frame); the
screen sleeps after 30 s and a tap then only wakes it, so tests want
`[power] screen_off_seconds = 0`.

## The page that said "connected" to a switched-off access point (2026-11-05)

Two defects in the Wi-Fi page, and they came from the same place: the page and `wifi.c` were
reading a cached list where they needed the supplicant's live state.

**"Connected" was a flag from the last scan, not the link.** `refresh_networks()` took `current`
from the `[CURRENT]` column of `list_networks`, and `wifisettings.c` drew its "Current network"
heading and the "Connected" line under a name from that flag. `[CURRENT]` means "the network
wpa_supplicant has selected", which it keeps while it scans for an access point that has been
switched off and drops only when it gives up, so the page went on naming the network for as long
as the radio kept looking — and it was rebuilt on scans and commands only, so even a real
disconnect would not have reached it.

`read_link()` in `wifi.c` now reads `wpa_state` and nothing else: a network is connected when it
says `COMPLETED` and its SSID is the row's. `refresh_networks()` recomputes every row's `current`
from that, `poll_status()` refreshes the list on the transition in and out of
`WIFI_STATE_CONNECTED` (a refresh forks, so transitions only), and `poll_cb()` watches the state
too (`drawn_connected`) so the page drops the section on the next poll rather than on the next
scan. `rebuild_list()` clears `current` on every row when the state is not connected, as a last
guard against a stale list.

**A forgotten network came straight back.** `read_saved_networks()` preferred
`/data/wifi_network.txt`, which `sys_server` rewrites only when asked for `WIFI:LIST_NETWORK` —
a command this player never sends. The file therefore held whatever the stock player last put
there, and a network removed with `WIFI:REMOVE` stayed in it for good, `[CURRENT]` and all.
`wpa_cli list_networks` now comes first and the file is the fallback for a firmware whose control
socket cannot be reached. The empty answer deserves its own line: `wpa_cli` prints just the
header when the list is empty (34 bytes), so `strchr(buf, '\t')` — the old test for "was there
anything" — read a successful empty reply as a failure and fell back to the file. The exit status
is what says whether there is a reply.

`do_forget()` also had two holes. It disconnected only when the *cached* flag called the network
current, and it never checked that the entry had actually gone. It now judges the link from
`read_link()`, and its outcome is the live list afterwards. Which brought the second half of
this: **`WIFI:REMOVE` is acknowledged before wpa_supplicant applies it.** 20 ms after "OK" the
entry is still in `list_networks` (61 bytes: header plus the row) and only at ~300 ms does the
list shrink to the 34-byte header, so the immediate check called the removal failed, the retry
sent a second `REMOVE`, and the refresh that followed republished the row as "Saved, out of
range", which then stayed until the next scan. `do_forget()` waits the entry out now — 250 ms
steps, 2 s ceiling, one retry — and only then refreshes.

Finally the row's tap: `LV_EVENT_CLICKED` fires on release whether or not the press was long, so
a long press opened the menu *and* ran the tap, which on a saved row is a connect: the network was
re-added under a new id a moment after "Forget network" removed it. The row is on
`LV_EVENT_SHORT_CLICKED`; a plain tap still opens the password page, a long press only the menu.

One more thing was asked for on the way: a way back to the router's own addresses without
knowing that an empty field is the answer. The DNS page has a third row -- `wifi_dns_reset`,
"Reset to the router's", a `settingsrow_action` so it carries no chevron -- which is
`netdns_set("", "")` and a toast. Measured: `[net] dns1 = 9.9.9.9` in the config and
`nameserver 9.9.9.9` at the top of `/etc/resolv.conf`; one tap, and the file is back to the
`# wlan0` lines it had (`nameserver 1.2.3.4 # wlan0`, `search lan # wlan0` both kept) with the
override gone from the config. The language tag comes from `tools/lang_wifi_net.py`, whose
`.ini` files are pushed to `/usr/resource/sonix/language/` on the device -- a player rebuilt with
a new tag otherwise shows the tag itself (`wifi_dns_reset` on the row).

**Measured on the V3.** Connected to the hidden hotspot `GT Neo2T` (profile needs `scan_ssid=1`,
it is never in the scan): the page showed "Current network → GT Neo2T → Connected". Hotspot off:
on the next poll the section was gone and the network sat in "Available networks" as "Saved, out
of range", with `wpa_state=SCANNING` and no `Connected` anywhere. Forget of a test profile:
`list_networks` empty 0.9 s after the tap, the row gone from the page without a scan, and still
gone after a reboot.

## Automatic shutdown does not run on the charger (2026-11-07)

`power_timer_cb()` held the shutdown timer at zero for a lit screen or a busy player, and the
cable was not on that list: with auto power-off on (15 min … 6 h), a player left plugged in went
off on schedule. Fixed in `power.c`: the tick restamps `g_last_active_boot_ms` while
`usb_vbus_present()`, the firing test carries `!on_charger` as a race guard, and the RTC-alarm
branch after a `mem` wake checks the cable too. The timer therefore starts counting from the
moment the cable comes out, not from the last time the screen was on. Rationale recorded in
`docs/POWER.md`, item 5. Target build (`docker/build.sh`) passes; ABI check still reports nothing
beyond glibc 2.16.

### Verified on the device, 2026-11-07

Flashed through recovery as `v3_analog.upt` (md5 `6f3c0bff7e6cc33078c4cbcb06f2290f`, build_version
`071120261246`; the previous image was kept on the card as `v3_analog_20261105.upt`). Auto power-off
set to 15 min in `/data/device_config.ini` -- note that it is the file the player reads, and that
an unknown `screen_off_seconds` (45) is normalised to the default 30 s at startup, which is how the
reading was confirmed.

- With the cable in: `15:01:00 power: screen off`, the 15-minute deadline fell at 15:16, and the
  device was still up and answering adb at 15:24, with no `automatic shutdown` line.
- With the cable out (the control): `18:13:28 power: mem: RTC wake in 846 s for the automatic
  shutdown` -> `18:27:35 power: automatic shutdown: RTC wake after mem: the idle time has run out`.
  That is the branch carrying the new `!usb_vbus_present()`, so the gate does not disable it.

adb on this port is USB only, so a cable is also VBUS: "unplugged with adb" cannot be produced, the
control has to be done by hand.

## Two lineages, and the tags that live on both

`main` and `upstream-1.3.0` carry parallel copies of the same commits: identical subject, author and
date, different parents. The release tags up to `0.2.0-rc7` exist on both lines. The canonical ones
are the remote's, and they are the `main` lineage (`0.1.0` = `c16e90a`); the `upstream-1.3.0` copies
sit on the `bd5cf69` line and are only reachable through that branch.

`git push --tags` therefore reports `(already exists)` for those twelve tags even when the work is
done -- git never updates an existing tag without `--force`. `git fetch --tags --force` aligns the
local copies with the remote, and the old-lineage commits survive through `upstream-1.3.0`. Nothing
on the remote needs rewriting: forcing the tags would point the release links at the other lineage.

## Leaving a page unloads an app addon (2026-11-21)

`addon_unload_offstage()` (`src/addon/addon.c`) is called as the last statement of `load_screen()`
(`switcher.c`) and only **queues** the work: the scan runs one LVGL cycle later from
`lv_async_call()`, re-reads `lv_screen_active()`, and stops + `dlclose()`s the app addons whose
manifest says `"unload": "leave"` and none of whose registered screens is active. Deferred because
`load_screen()` runs inside a tile's event callback: deleting that page's widgets inline, and
unmapping a library with its own code on the stack, are both the kind of thing that only breaks on
the device.

Failure policy is the soft one — `stop()` returning false leaves screens, mapping and tile exactly
as they were (`leave_refused`, log `cannot unload on leave`), unlike the card path, which deletes
the screens and leaks the mapping on purpose. Services never take this path even with the key.

The teardown is shared, not duplicated: `slot_forget_screens()` + `slot_release(slot, safe)` are what
`addon_unload()` walks too, so there is one order and one set of pointer rules.

Device run of the same day (2026-11-21): eleven app addons with the key, every service without it.
Each app logged `opened` then `stopped` and its `addon.so` left `/proc/<pid>/maps`; `yandex` stayed
mapped; the store was stopped mid-download in 6 s; gravity gave its ~2 MB back (RSS 20184 -> 22148 ->
20184 kB) and joined its game thread. Nothing logged `cannot unload on leave` or `stays loaded`.

Traps met on the way, both already in `tools/README.md` and both costing an hour: injected touches do
not reset the 30 s screen-off timer, so every test tap after the timeout only wakes the screen (set
`[power] screen_off_seconds = 0` for the run and restore it afterwards); and the chevron is at the
*page's* top bar, which is y≈52 on an addon screen and y≈37 on a section page. `tools/touchinj.c`
already existed and already spoke protocol B -- read the tools before writing another one; what was
missing was not the injector but the screen being awake. On the simulator a scripted tap written
`"x y"` often does not register at all while `"drag x y x y"` does, and the edge swipe
`"drag 5 240 300 240"` is the reliable way back.

## Flashing the packed image from a shell (2026-11-21)

`echo recovery > /proc/jz/reset/reset` from adb does work, but the update file has to be verified
*after* it lands on the card, not just on the host. Twice in a row a `adb push` of `v3_analog.upt`
left it 522 240 bytes short with a zeroed head, and recovery then rebooted into the old system
without a word — the only trace was the card's file size (`55 115 776` instead of `55 638 016`).
The sequence that worked: push under another name, compare size and md5 twice (immediately and 20 s
later), `mv` to `v3_analog.upt`, `sync`, then the reset. Success is visible as `OS_version` in
`/usr/resource/sonix/components/system-info.json` and `/usr/bin/strace` being back (a hand-copied
binary leaves it missing).

While driving the panel with `keyinj`, remember KEY_POWER (116) is a *toggle*: sent to a screen
that is already on it turns the screen off, and every tap after that goes into a dark panel. Read
the last `power: screen (on|off)` line in `/mnt/sd_0/.local/sonix_player.log` and press the key
only when it says off.

## The OTA launcher, after the first device trial (2026-11-21)

`sonix_launch` now does the swap itself: pending on the card, lock in /data, a
backup of the old binary on the card, `rm` + copy + `fsync` + `chmod`, then the
child runs and writes `/data/update.ok` once the interface is up. Verified on the
device (install, confirm, and the rollback when the new player exits at once) --
the details and the trap are in `docs/PLAYER-UPDATE.md`, "What the trial showed".

The trap is worth repeating here because it looked like a bug in the launcher: a
start script that runs the new launcher **without `exec`** continues after the
reboot request returns, starts the old launcher during shutdown, and produces a
log in which the next boot seems to have skipped the new code entirely. Always
`exec`, and guard the fallback with `[ -x ... ]`.

## Over-the-air player updates: the decisions (2026-11-22)

The point of the exercise is updating the *player* over the network, not the image. Decisions, so they are
not re-litigated:

- **Index is hardcoded** to this repository's newest release asset,
  `https://github.com/Givemegitpls/sonix-player-tempotec-v3-analog/releases/latest/download/index.json`
  (`PLAYERUPDATE_INDEX_URL` in `src/system/device/playerupdate.c`). One project, one place to look;
  `[update] index_url` overrides it for a local server. No GitHub API call, no token.
- **Trust is TLS + the sha256 in that index**; no signature yet, and the documentation says so out loud
  (`docs/PLAYER-UPDATE.md`, "Where the index comes from"). A compromised repository is a compromised update
  channel — accepted consciously.
- **Notes come from the annotated tag message** (`git tag -l --format='%(contents)'`), escaped by
  `tools/make_update_package.sh` into both the manifest and the `<board>.json` index fragment. No notes file
  in the repository; `NOTES_FILE` exists only for test builds that have no tag yet.
- **The package is a plain tar** (`sonix-player-update-<board>.tar`), not `.tar.gz`: the player runs with
  about a megabyte of free RAM and inflating needs a dictionary plus a streaming state machine. 6.7 MB over
  Wi-Fi is the cheaper side.
- **The card is a temporary shelter**, not a home: the payload and the backup live there for the length of an
  update. The player itself stays in the rootfs, and the launcher swaps it with the player stopped.
- **The UI entry is the old one**: Settings → System → Update firmware → "OTA update", which checks on press
  and says `system_update_up_to_date` when there is nothing. No background checks, no prompt at start-up, no
  new menu row; the CLI modes (`--install-package`, `--install-update`, `--verify`, `--version-check`) are the
  only test surface.
- The image (`.upt`) path stays untouched and remains the way back: OTA never writes the kernel or the
  bootloader.

## OTA, the part that only the device could teach (2026-11-22)

The state machine first shipped with two markers: `/data/update.lock` written by the launcher and
`/data/update.ok` written by the player once its interface was up. It produced a rollback nobody asked
for -- the player of update N wrote `ok`, the launcher consumed it on the *next* boot, but if a new
update was staged before that boot, the launcher saw `ok` (old) plus `pending` (new), took the pair for
"the last transaction finished", deleted the fresh `pending` and started the old build. Then, to patch
it, the staging code began deleting `ok`... which left the old `lock` without its `ok`, and the launcher
read *that* as a failed update and rolled back to `player.prev` -- on the device, the build before last.
The cure is one marker: the launcher writes `lock` before the swap, the player deletes it when its
interface is up, and a `lock` that survives a boot *is* the failure. `/data/update.ok` no longer exists.

Two more, both from the same evening:

- The packer mounts only the player tree into the build container, so `git describe` there sees no tags
  and the binary called itself `1.3.0/unknown`. `build_player()` now passes
  `BUILD_VERSION_OVERRIDE="$(os_version)"`, and `os_version()` is computed **once, before the build**:
  it hashes the tree's changes, and a build produces untracked output, so a second call names the same
  commit differently (`6263b3b9` vs `16ce836e` in one run).
- `--install-update` / `--verify` used to run before `config_init`, so `[update] index_url` was invisible
  and the check went to the hardcoded GitHub URL (404, since nothing is published). The hooks moved
  after the settings are read; `SONIX_UPDATE_INDEX_URL` still overrides for tests.

What the device run proved: index -> decision -> download (7 MB, streamed to the card) -> archive
sha256 from the index -> manifest check -> `pending` -> reboot -> `sonix_launch: installed the new
player` -> new version running. And with a payload that exits at once: installed, died, next boot
`rolled back to the previous player`, the working build back.

Still blocked on one thing: the hardcoded index URL points at a release asset that does not exist yet.
Publishing the package and `index.json` (the CI job is written, the tag is not) is what turns this from
a local-server test into an update path.

## The stale lock across a flash (2026-11-22, on the device)

Flashing rewrites the rootfs and does not touch `/data`, so an `update.lock` written before the flash
survives it. With the one-marker state machine that is read as "the swap failed" -- and the launcher
restored `player.prev` from the card over the freshly flashed player (70b798e7 -> 0.5.2 on the first
boot after a flash). The lock now carries the rootfs's `build_version` (read from
`/usr/resource/sonix/components/system-info.json` by the launcher, another small read in the
freestanding code); a mismatch means the lock belongs to a rootfs that no longer exists, and the
launcher drops it without restoring anything. Missing `build=` is treated the same way.

## `requires_image`, and the About page's two versions (2026-11-22)

The About page showed `OS_version` from `system-info.json` -- the image's version -- and after a
player-only update it still named the rootfs, so the owner looked at the device, saw the old string
and reasonably concluded the update had not happened. "Build number" there is now
`player_version()` (the running player), and the image's version moved under Developer options.

`requires_image` is how a package says "this needs a rootfs at least this base" (a launcher change
cannot travel as a package, because the launcher is the way back). `make_update_package.sh` takes it
from the environment, the index carries it, and `playerupdate_install()` compares it with the running
image's base before anything is written. Refusal, not a warning -- the card cannot install what the
image cannot support.

## The browser firmware page: what the image actually is (2026-11-22)

**`SYSTEM.UBI` is a bare UBIFS image, not a UBI container.** No EC/VID headers anywhere in it; the
packer only calls `ubireader_extract_files` because ubi_reader reads both formats. Measured on the
stock 1.3 `.upt`: `leb_size=0x1F000`, `leb_cnt=374`, `max_leb_cnt=480`, `min_io=0x800`,
`default_compr=lzo`; 2546 inodes (186 dirs, 2036 files totalling 69 114 927 bytes, 324 symlinks, no
device nodes, no FIFOs, no hard-linked files, no xattr nodes); 18 060 data nodes, of which 16 485 are
LZO and 1 575 uncompressed. So a reader needs no UBI layer at all, and a writer needs no eraseblock
volume.

Node facts the reader depends on: UBIFS data blocks are 4096 bytes (`key[1]` = `(type << 29) | block`);
`ch.crc = crc32(node[8..len])` with a 0xFFFFFFFF seed and **no** final inversion (i.e. the raw register,
`zlib.crc32(...) ^ 0xFFFFFFFF`); node types are 0-based (`UBIFS_INO_NODE=0`, `DATA=1`, `DENT=2`,
`PAD=5`, `SB=6`, `MST=7`, `IDX=9`); the superblock's `padding[2]` puts `key_hash` at 26 and `leb_size`
at 36; a dent node's fixed part is **56** bytes (ch 24 + key 16 + inum 8 + pad 2 + nlen 2 + type 1 +
pad 3), then the name and a NUL. A linear pass over all LEBs keeping the highest `sqnum` per inode,
per (inode, block) and per (parent, name) rebuilds the committed tree without walking the index
B-tree -- 7 500 nodes in a few hundred milliseconds.

## The browser firmware page: the wasm build (2026-11-22)

`mkfs.ubifs` is compiled for wasm32 by `sonix-packer/tools/wasm/build.sh` in the image
`sonix-packer/docker/wasm` (Ubuntu 24.04 + apt `emscripten` 3.1.6); output,
`sonix-packer/build/wasm/out/mkfs_ubifs.{js,wasm}`, is git-ignored and served by the pages workflow.
Sources are Ubuntu pool tarballs pinned by sha256 in `tools/wasm/inside.sh`: mtd-utils 2.2.0 (the same
version the packer's own tools image has), lzo 2.10, zlib 1.3.2.

Four things the build taught, each of which costs an hour to rediscover:

- Debian's clang renames a wasm `main` to `__main_argc_argv`, so `-sEXPORTED_FUNCTIONS=_main` fails
  with "undefined exported symbol". Build mkfs.ubifs with `-Dmain=mkfs_ubifs_main` and call it
  through `web/lib/mkfs-ubifs.js` with argv marshalled by hand.
- `-sENVIRONMENT=web,worker` only: emscripten 3.1.6's node loader reads `__dirname`, which an ES
  module has not got. A Node harness passes `wasmBinary` and never hits that path.
- mtd-utils wants `<linux/types.h>`, `<linux/fs.h>`, `<asm/byteorder.h>` and `<uuid.h>`; the first
  three are stubs under `tools/wasm/include` (asm/byteorder.h must pull in linux/types.h -- ubi-media.h
  names `__be32` and expects them), the last is a 20-line v4 UUID in `tools/wasm/src/uuid.c`.
  `WITH_LZO`/`WITH_ZLIB` must be defined or `-x lzo` is "bad compressor name", and lzo needs
  `lzo1x_9x.c` for `lzo1x_999_compress` (`favor_lzo`), not a `lzo1x_999_compress.c`.
- emscripten's ioctl syscall **aborts** on an unknown request, and mkfs.ubifs makes exactly one kind
  (FS_IOC_GETFLAGS). Build it with `-Dioctl=wasm_ioctl_stub`; the stub answers ENOTTY.

Mounting the tree: do **not** copy it into MEMFS (69 MB of files, and modes come out of MEMFS
defaults). `web/lib/mkfs-ubifs.js` mounts a custom read-only FS over `web/lib/vfs.js`, which serves
`read()` from lazily decompressed nodes. Two emscripten behaviours had to be worked around there: a
directory needs a `llseek` stream op or `getdents` fails with ESPIPE (70), and `FS.readlink` resolves
a link against its directory while mkfs.ubifs stores the raw target -- it has to be overridden.

## The browser firmware page: the ISO the updater reads (2026-11-22)

The stock `.upt` is plain ISO9660 (no Rock Ridge: `_GITIGNO.;1`), one flat directory, PVD at sector 16,
terminator at 17, path tables 18/19, root directory at 20, files from 24. The writer in
`web/lib/iso9660.js` builds the same shape. **7-Zip refuses the whole image if the PVD's reserved byte
882 is not zero** (`-- Cannot open the file as archive`), which wastes a while because `isoinfo` and
the kernel's isofs are perfectly happy with a space there. The root directory's declared size must
include the `.` and `..` records and is rounded up to a sector.

## The browser firmware page: verifying it (2026-11-22)

`node sonix-packer/tools/webtest/run.mjs read|write` runs the page's own modules (plain ESM over
Uint8Array) under Node on a real image, with the wasm module loaded from `build/wasm/out`:

- `read` compares the tree the page reads with `ubi_reader`'s extraction of the same file --
  kinds, modes, sizes, symlink targets and sha256 of every file's contents (LZO included);
- `write` then packs that tree with the wasm mkfs.ubifs, reads the image back and compares again,
  and can write the ISO out.

Both directions pass on the stock 1.3 image (2545 entries, contents hashed). The rebuilt `.upt` opens
in 7z, extracts `UBOOT.BIN` with the stock md5 `1f54858d...`, and its `SYSTEM.UBI` extracts with
ubi_reader. A reference tree for the *port* has ~916 entries, not 2546, and that is not a truncated
extraction: `install_tree.sh` deletes `usr/resource/{litegui,layout,str,fonts}`, the bulk of the
vendor image's file count. (`sonix-packer/build/verify/SYSTEM`, the packer's own extraction, is the
tree to compare a `build` run against.)

The whole page pipeline is `run.mjs build`: install + trim + mkfs + UPDATE.TXT out of
`payload.tar.gz`, compared with `build/verify/SYSTEM` -- modes, contents and symlinks all agree
(916 entries). `make_payload.sh` writes the payload (26 MB gzipped, 40.8 MB of files: player,
launcher, `assets/BLAZE`, `assets/V3ANALOG`); `stage_site.sh` stages `_site/` the way
`.github/workflows/pages.yml` deploys it. Two emscripten details that make the mount work: a
directory needs a `llseek` stream op (else `getdents` fails with ESPIPE, error 70), and
`FS.readlink` has to be overridden to return the raw target, because the default resolves it against
the link's directory while mkfs.ubifs stores it verbatim.

`web/lib/install.js` is a port, not a reimplementation, and one thing there is easy to get wrong:
`updateDigests` must not treat "the text did not change" as a failure -- the stock kernel's digest is
already correct, so its block rewrites to itself.

Two more facts from the first smoke test of the page (2026-11-22): the whole build in headless
Chromium (10 s for the stock image) produced a `.upt` **byte for byte identical** to
`run.mjs build --payload-archive` on the same payload — sha256 `abb9d8d4…`, 55 330 816 bytes — which
is the reproducibility claim the page makes, measured. Driving the page needs only chromium plus CDP
over Node's global `WebSocket`: navigate, fetch the image into a `File`, put it on the hidden input
through a `DataTransfer`, poll `#result`, click `#download` with
`Browser.setDownloadBehavior` pointing at a temp dir.

Bugs that only the browser found, both trivially cheap to avoid next time: `readFirmwareIso`'s map
holds entry objects, so `system.data.data` is `undefined` (the Node harness had passed the entry
along, the worker passed only the contents); and a test copy of the vendor image staged inside
`_site/` has to be deleted afterwards, since `_site/` is a published directory.

`sonix-player/Makefile`'s version string had a `#` that make read as a comment: off-tag builds were
named `1.3.0/` -- no commit, and two different builds indistinguishable, which `version_decide` can
only answer with `SAME`/`ASK`. Fixed to `\#` (2026-11-23). The three shapes now, measured in a clone
with a tag and a modification: `1.3.0/#57b1aea` off a tag, `1.3.0/0.5.0` on one, `1.3.0/0.5.0-dirty`
with local changes. `semver_test` has cases for the empty tail so the shape cannot come back
silently.

The page's version selector (2026-11-23): `versions.json` is generated at deploy time by
`sonix-packer/tools/make_versions_json.sh` — **one entry**: the greatest tag version whose release
carries a `firmware-payload-<board>.tar.gz` asset (`sort -V` over tag names, not `published_at`, so a
republished old tag does not win). Nothing is built from the working tree: the pages workflow no
longer compiles the player (and needs no MIPS toolchain), only the wasm mkfs.ubifs. With no such
release, `versions.json` is written empty and the page says so; `stage_site.sh` adds a single `local`
entry built from the tree, which never reaches the published site.
A browser cannot fetch a release asset: `github.com/.../releases/download/...` 302s to
`release-assets.githubusercontent.com`, which sends no `Access-Control-Allow-Origin`.

So the release stays the canonical, complete archive and the site serves it in halves, split at
deploy by `make_site_payload.sh`: `payload/<tag>.player.tar.gz` (~2.9 MB: payload.json, sonix_player,
sonix_launch) and `payload/blobs/assets-<sha:12>.tar.gz` (~22 MB, **content-addressed**, so versions
with unchanged assets share one blob and the browser caches it). Measured: a local stage is 26 MB (2.9 MB player + 23 MB asset blob); a second version would add
2.9 MB. Each entry carries sha256 for both halves, checked
before unpacking; entries with a single `url` (the pre-split layout) still load. Default selection is
the newest release; without releases the list is just `main`, which is what `stage_site.sh` produces.

The selector labels a build with the image's version, `<vendor firmware>/<port version>` — measured:
`1.3.0/0.5.0 · 2026-11-23 · 25 MB` for a release, `1.3.0/#57b1aea-dirty · this page · 25 MB` for a
branch build. The release tag is the port's own version (`0.5.0`); the `1.3.0` tag in this repository
is the vendor base marker (what docs/UPDATING.md merges against) and carries no release.

- 2026-11-23, `carmine-bin/sonix-player-tempotec-v3-blaze` (`blaze-port`): the V3 Blaze
  (`V3_ANALOG_2025`) runs **Linux 4.4.94**, not the Analog's 3.10.14 (`tempotec-v3-blaze-mod`,
  `docs/evidence/bluetooth-receiver-airtime.json`). Its packer ships the stock kernel untouched
  (`kernel/xImage-BLAZE` absent = `ota_update.in` kernel lines copied as-is) and repacks the
  official v1.3 rootfs, so the image carries TempoTec's rootfs wholesale; the port also commits
  prebuilt MIPS `libfdk-aac.so.2` (Fraunhofer, GPL-incompatible) and Amazon/Dalton Maag's Bookerly
  fonts into `assets/BLAZE`.
- 2026-11-23: the licensing work (fonts, FDK-AAC, audit) is written up as `TODO.md` in the repo
  root, with the verified facts and code sketches. Facts worth keeping: FDK's licence allows binary
  redistribution if the notice ships, the source is available and patents are handled separately;
  `assets/BLAZE/.../fonts/japanese*.otf` are Fontworks FOT-RodinNTLG Pro (commercial), Bookerly is
  Dalton Maag, MiSans (Xiaomi) allows embedding but requires attribution and forbids distributing
  the font files on their own; `libfdk-aac.so.2` exists only in `assets/V3ANALOG` and is what
  `bt-src/build.sh` extracts from Debian non-free into `bt-src/sysroot`.
- 2026-11-23: this repo was forked off `carmine-bin/sonix-player-tempotec-v3-blaze` (`blaze-port`,
  merge `218bfee` is an ancestor); `upstream` is `Jepl4r/sonix-player`, which carries only
  `assets/R1` and `assets/R3PII`, so `assets/BLAZE` (44 files, 27 MB, mostly fonts and the 12
  language files) is never touched by a merge and is maintained by hand. Only 14 source files
  added by that branch remain. Landmine: `assets/BLAZE/.../system-info.json` still names
  `"ota-repo": "carmine-bin/sonix-player-tempotec-v3-blaze"`; our `assets/V3ANALOG` copy overrides
  it, but `verify` does not check that the built file has no `ota-repo` (`TODO.md` 15.1).

The page is pinned to a tag (2026-11-24): `pages.yml` has no `push` trigger at all — only
`workflow_dispatch` with a required `tag` input, and both jobs are gated on
`github.ref == 'refs/heads/main'` (the `github-pages` environment refuses every other ref, and a
release event's ref is the tag). The run checks the tag out, builds the wasm from it and asks
`make_versions_json.sh <site> <repo> <tag>` for that tag's release payload, so the published site is
always the build of a known tag. `player-package.yml` ends with
`gh workflow run pages.yml --ref main -f tag=<tag>`. A missing release or a payload for another board
is a hard failure, not an empty list.

The guard bug that broke the live page: `checkRootfsIdentity` read
`usr/resource/sonix/components/system-info.json`, which is a file the *port* installs — the stock
rootfs has no such path, so every build stopped with ENOENT before installing anything. The vendor
states its identity in `usr/resource/config.json` (`{"type":"product","firmware_name":"v3_analog",
"ota_name":"TempoTec V3_ANALOG","version":"1.3",...}`), which the port never overwrites; the guard is
`checkVendorConfig` now and `guard.test.mjs` feeds it fixtures.

## Where the stock 1.3 `.upt` comes from (2026-12-01)

The vendor never published 1.3 for the V3 Analog on its download page: as of today it still
offers only "TempoTec V3 Firmware V1.0" (`V3_Firmware_V1.0.rar` on Google Drive), and the May 2025
Wayback snapshot of that page says the same. TempoTec support sends 1.3 on request — that is how it
reached the forum: 4pda thread `showtopic=1082004`, post #2289 (17.02.25, linkinpeal), attachments
`v3_analog.zip` (39.29 MB) and `v3_analog.upt.txt` (49.06 MiB), i.e.
`https://4pda.to/forum/dl/post/32568663/v3_analog.zip` and
`https://4pda.to/forum/dl/post/32568676/v3_analog.upt.txt`; anonymous requests get 404, the
attachments need a forum login. The header's "Прошивка V3-A v1.3" link points at that post
(`p=135333290`). Our own copy, `sonix-packer/v3_analog_original.upt` (51,447,808 bytes), checks out:
`VERSION.TXT` `name=v3_analog`, `ver=2024-12-24T11:00:26+08:00`, `UBOOT.BIN`
`1f54858d6b4e6f482a81a3378c0e5bf8`, `UIMAGE.BIN` `35889275f8bed2f967a18f6a8b66495c` — it is the
same file as the forum's `.upt.txt`.

## The vendor 1.0 kernel against 1.3 (2026-12-01)

For the record, since a 1.0 `.upt` is downloadable from the vendor page and 1.3 is not: the two
kernels are the same tree, `Linux 3.10.14`, gcc 4.7.2 (Ingenic 2015.02), `changzez@hibyserver`,
PREEMPT, base `0x80010000`, and the decompressed images are both 7,126,564 bytes. The 1.3 text is
`0x320` bytes shorter and its entry point is `8051ce20` against `8051d140`. Recovered symbol tables
(`vmlinux-to-elf`) have 21,446 symbols (1.0) and 21,443 (1.3); 15,357 functions sit at identical
addresses and only these changed size: cw2015/cw_battery (`cw_bat_work` -260, `cw2015_probe` -140,
`cw_battery_get_property` +120, `cw_update_config_info` -56, `cw_bat_suspend` -36, `cw_bat_resume`
-28, `cw_update_vol` -24, `cw_init` +20), `axp2101_charger_probe` +52, `jzmmc_detect_interrupt`
-48, `ak4493_lch_vol_put`/`ak4493_rch_vol_put` +20 each, `ex_ak4493_dsd_digital_filter_put` +8.
Gone in 1.3: `cw_read`, `cw_update_charge_status`, `cw_update_time_to_empty`, `write_config_info`;
new: `get_charge_state`. New strings: `real_SOC`, `chgtermcur`, `lch volume: %d`, `rch volume: %d`,
`config didn't match, need update config`. bcmdhd was rebuilt (`bcmdhd_1.363.125.7`, 24 Dec 2024),
and its `Error: The new ATHD set fail` / `Error: The new config set fail` / `JZMMC: delayed %d msecs
detect` messages are gone. Nothing in jz-fb / pan_display / LCDC changed: the display path and the
`SET_SLEEP` panel ioctl are the same code in both. So the 1.3 kernel is a battery/charging (the
overheating fix), SD-detect and AK4493-volume maintenance build, not a different display or audio
transport.

## Building on the vendor 1.0 (2026-12-01)

`STOCK=/path/v3_analog.upt STOCK_UBOOT_MD5=e1b0c012da7094b8a9686f15c9132ce1 SKIP_PLAYER_BUILD=1
./v3_analog_packer.sh` packs a working image on the 1.0 base: `out/v3_analog.upt` comes out 55,638,016
bytes with `UBOOT.BIN` `e1b0c012…`, `UIMAGE.BIN` `49d032f8…` (1.0's kernel, untouched), `VERSION.TXT`
`2024-01-30T12:04:53+08:00`, and `UPDATE.TXT` matching the packed `SYSTEM.UBI` (`24a3ad7e…`) and the
kernel. `install_tree.sh` needs nothing from 1.3; `trim_stock.py` works because the library sets of
the two bases are identical. The only guard that refuses 1.0 is the browser build
(`web/lib/guard.js`, `checkVendorConfig` wants `"version":"1.3"` in `usr/resource/config.json`),
never the shell packer.

The resulting tree has 453 files against the 1.3 build's 458; the differences are exactly the vendor
files the port does not ship — `usr/resource/config.json`, `bluealsa_config`, `config_2025.json`,
`ot_devices_2025.json`, `set_functions.json` — and three vendor binaries that differ between the
bases (`sbin/adb`, `sbin/adbd`, `usr/bin/dmrd`) plus `usr/resource/ot_devices.json`; the port's
player, launcher, languages and assets live in `usr/resource/sonix/` and are base-independent.
`OS_version` in `assets/V3ANALOG/…/system-info.json` is *Sonix's* version (1.3.0 today), not the
vendor base, so it reads `1.3.0/<build>` on a 1.0 base on purpose -- the owner asked for this to be
left alone; nothing else in the image names the base. Worth remembering that the 1.0
kernel is the one without the battery/charging rework (see the kernel note above).

Flashed the 1.0-based image (`out/v3_analog.upt.1.0`, md5 `abb76da4…`) on the test unit on
2026-12-01 via `echo recovery > /proc/jz/reset/reset` (adb back after 60 s). It boots: kernel
`#1 PREEMPT Tue Jan 30 12:03:46 CST 2024`, `sonix_player` `8a266661…` running, panel up, `/data`
(ubi1_0) untouched — same files and timestamps as before the flash. `usr/resource/config.json` and
the other four 1.3-only vendor files are gone, as expected, and nothing noticed. About reads
`1.3.0/9c697d7d`, which is Sonix's own version and does not change with the base. Rollback image
stays on the card as `v3_analog_20261116.upt`
(`9d94427c…`, the 1.3 build): rename it to `v3_analog.upt` and repeat the recovery echo.

## Two accepted bases in the guard (2026-12-01)

The owner asked for the image to be accepted from either vendor base, with 1.3 named as the
recommended one and the vendor's download page linked. `web/lib/guard.js` now carries `BASES`
(1.3: uboot `1f54858d…`/kernel `35889275…`, rootfs `usr/resource/config.json` `"1.3"`; 1.0: uboot
`e1b0c012…`/kernel `49d032f8…`, and the *absence* of that file), `checkImageFiles` returns
`{base,…}` and refuses a mix of the two halves, `checkVendorConfig(text|null,{base})` checks the
rootfs against the base the bootloader named, and `worker.js` logs `Vendor base <x>: bootloader,
kernel and rootfs all name it`. `BASES` is the only place the digests live now; the old
`STOCK_UBOOT_MD5`/`STOCK_KERNEL_MD5`/`VENDOR_BASE` exports are gone. The shell packer accepts the
same two bootloader digests by default (`STOCK_UBOOT_MD5` stays as a colon-separated escape hatch),
checks the kernel pairing, prints the base and warns on 1.0. Tests: `node
sonix-packer/tools/webtest/guard.test.mjs` (16 cases, both bases, refusals) — and the guard was
also run against the real 1.3 stock, 1.0 stock, both built images and a hand-made mixed image. The
wasm harness (`tools/webtest/run.mjs`) needs `tools/wasm/build.sh` first; it is not built here.
Docs updated: README, docs/BUILD.md §2, docs/FIRMWARE-WEB.md, docs/V3-ANALOG.md. `OS_version`
(`1.3.0`) is Sonix's version, not the base — leave it alone.

## Running the web builder locally without emscripten (2026-12-01)

`sonix-packer/tools/wasm/build.sh` needs the `tempotec-wasm-tools` image and a network apt — but the
wasm is our own published artifact, so `curl` the two files from the deployed page into
`sonix-packer/build-wasm/out/` (`https://givemegitpls.github.io/sonix-player-tempotec-v3-analog/wasm/mkfs_ubifs.{js,wasm}`,
75 KB + 153 KB) and `stage_site.sh` accepts it (it only checks the .wasm is there). Then
`cd _site && python3 -m http.server 8000`.

For `tools/webtest/run.mjs read --ref DIR` the reference tree has to be an extraction with modes
kept: `ubireader_extract_files -k` needs root, so run it in the `tempotec-fw-tools` image (already
local, no pull), and afterwards `chmod a+rx` only *directories* (`-type d`), never `-R a+rX` — that
adds the x bit to files like `0744` pngs and produces hundreds of false mode failures (`a+rX` does
exactly that: 0744 has owner-x, so other gets x too). Faithful extraction gives 2 failures: the
0700/0750 dirs the chmod had to open (`var/lib/sudo`, `etc/sudoers.d`).

## The page deploy that failed on apt, and the image cache (2026-12-01)

The first run of `pages-web.yml` (`eeb326a`, run 46664252879) died in "Build mkfs.ubifs for
the browser" after 11 minutes: `docker build` was reinstalling emscripten from
`archive.ubuntu.com` (225 MB, indexes at 218 kB/s), the mirror started dropping the fetches
(`Err:62 ... Connection failed [IP: 185.125.190.81 80]`, `Cannot initiate the connection ...
connect (101: Network is unreachable)` for every IPv6 address), and apt gave up. Nothing in
`tools/wasm/` or the Dockerfile had changed since the 24.11 run that succeeded — the image is
built from scratch on every run, so every deploy was one slow mirror away from failing.
The deploy job was skipped and the live page stayed on the 24.11 tree.

Fixed by caching the image itself: both `pages.yml` and `pages-web.yml` carry a
"Cache the wasm image" step (`path: ~/.cache/tempotec-wasm`, key
`wasm-image-<hashFiles of the Dockerfile>`) and the build step does `docker load` if the
tarball is there, `docker save` after building if it is not. The tarball is 483 MB
(`docker save` of the 2 GB image) — within the 10 GB cache budget. Verified locally both
ways: cache miss (build.sh builds, save runs) and cache hit after `docker rmi` (`Loaded image:
tempotec-wasm-tools:latest`, then a compile with no apt at all). The Dockerfile's apt calls
now carry `Acquire::Retries=10`, `Acquire::ForceIPv4=true` and `Acquire::http::Timeout=30`;
the IPv4 pin matters because the container has no IPv6 route and apt burned whole retry
rounds on it. A fresh `docker build` with the edited Dockerfile was run locally and succeeds.

## http: the media proxy answers 206 for the whole file (2026-12-06)

`stream_open_once()` in `src/system/net/http.c` accepted only `status == 200`.
The proxy in front of the media answers `206 Partial Content` with
`Content-Range: bytes 0-<last>/<total>` even when nobody asked for a range:
it is baked into the very URL the API serves. The result — `http_stream_open()` returned
false, the caller (in the piped addon this is `pplay.c`) deleted the partially downloaded file and
said nothing: not a line in the log, not a message on the screen.

Fix: 206 is accepted when `Content-Range` starts with `bytes 0-` (or
there is no header); 206 starting elsewhere than zero is still rejected, because that is
a chunk of a file, not a file. The fix sits in the tree `sonix-player/src/system/net/http.c`
uncommitted; the binary with it has been tested: the file downloads in full.
`http_get()` is untouched — API and covers arrive with 200.

## mp4.c does not know fragmented MP4 (2026-12-06)

`src/system/decode/mp4.c` reads the ordinary `stts/stsz/stco` and on a file where there are no
sample tables (a small `moov` + `moof`/`mdat`, i.e. a DASH track), it says
`is not an MP4 with audio we know how to play`, after which `Audio: Failed to open
decoder` and the track stalls. That is what every modern Piped looks like now: it serves
separate tracks, does not offer `itag 18` (muxed).

To play this, an index of fragments is needed in `mp4.c`: `mvex/trex` for the
defaults, then `moof`/`traf`/`tfhd`/`tfdt`/`trun`, from them
`frame_location()/frame_time()/frame_at_time()/mp4_audio_frame_count()`;
sample sizes read lazily, as `stsz` does now. An unfinished tail (the file is still
downloading) — index only whole fragments. Estimate ~250-350 lines;
audiobooks and ALAC go by the ordinary tables and are not affected.

## No WebP covers (2026-12-06)

The instance proxy serves covers as `image/webp` (`/vi_webp/...`, and for a `.jpg`
request too). The player decodes JPEG/PNG/GIF: `LV_USE_LIBWEBP` is off
(`lv_libwebp.o` is a 48-byte stub), libwebp is not built in the toolchain. It is enabled
only by building libwebp for mipsel (the same way as freetype/opus) plus
candidates in `albumart`/`cover`.

## The file manager plays tracks (2026-12-06)

The reference is the `files` addon from `../sonix-player-addons/files/`: it is a copy of
`src/gui/library/filespage.c` (and `imageview`/`textview`) with one added
branch in `row_clicked_cb`. Ported into the firmware with the same change: a tap on
`EXT_AUDIO`/`EXT_AUDIOBOOK` calls `player_play_file(file)` (queue — the folder,
as in the browser) and `switch_screen(player_screen)`. `player.h` and `switcher.h`
were already included in `filespage.c` — the build required no changes.

## Backport v1.3.3: upstream moved, ancestry repaired (2026-12-06)

Upstream moved: `Jepl4r/sonix-player` → **`Tartarus6/sonix-player`** (the old
URL returns 404, https and ssh). Tags are now `v1.3.1`, `v1.3.2`, `v1.3.3`;
the latest release is `v1.3.3` (`c54f8e4`, 2026-11-26), tag `1.3.0` (`a488e25`)
remained an ancestor.

Ancestry was lost by a rebase: commit `16a3d3a` "Merge tag 1.3.0" did not have
`1.3.0` as a parent, its tree matched the real merge `def9232` (branch
`upstream-1.3.0`) everywhere except one binary. Fixed once, without
rewriting: `git merge -s ours 1.3.0` (the tree does not change, a second
parent is added), then `git merge --no-ff v1.3.3`. After that the merge base is
`1.3.0`, and exactly 73 commits arrived (112 files, +20k/−1.1k), 13 conflicting
files. Do not rebase upstream history any more.

What came: redesign of the graphical EQ (`gui/audio/eqpage.c`, `eq.c/h` on
tenths and band width), Japanese kana/kanji keyboard (`system/input/
kana.c`, `jpdict*.c`, `kblayout.*`), ListenBrainz (`system/listenbrainz/`,
`gui/settings/listenbrainzsettings.c`), Hebrew (fonts + `fonts.c`),
Norsk/Ukrainian, covers load earlier, `playcount.c` now ticks by itself.

Conflict decisions: `README.md` and `sonix_firmware_packer.sh` — ours;
`eqsettings.c` — upstream (the page moved to `eqpage.c`, our `build_eq_page`
removed); `quickpanel.c` — upstream (bit-perfect disables the buttons) + our
L/M/H volume indicator; `medialist.c` — our `row_update_quality(index)` + upstream
durations; `musicsettings.c` — upstream structure, our `build_filter_page`
(AK4493) and three-position volume (pills at `gain_level_count()==3`)
transplanted into its `musicsettings_init()`.

Last.fm was thrown out of the firmware (it will move to addons as a separate task): removed
`system/lastfm/` and `gui/settings/lastfmsettings.*`, hooks removed from
`playcount.c`/`main.c`/`power.c`. ListenBrainz stayed. The shared upstream
`playcount` called `lastfm_note_play()`, which our old code did not have —
so removing was cheaper than a bridge.

Deferred (not done): lazy keyboard building. Previously `kb_build()` built
~150 objects on first show; in v1.3.3 `keyboard_create()` builds everything
at once, and our `kb_build`/`kb_tray_shown`/caret-gating via `shown.h` are lost
(the file was taken from upstream wholesale). Bring back with a separate change on top of the new
`keyboard_create()`, if memory/startup start to pinch.

Languages: three-way merge of `R3PII` (1.3.0→v1.3.3) into `assets/BLAZE`; added
`Norsk.ini`/`Ukrainian.ini` and appended 28 fork keys to them in English text.
`scripts/check_languages.py` from v1.3.3 is kept, but `.github/workflows/
language-check.yml` was removed: it turns red on the already existing gaps in R1/R3PII.
Hebrew fonts copied into `assets/BLAZE/.../fonts/`.

Scaling: `scale_gui.py --write` ran over eqpage/eqsettings/
listenbrainzsettings/keyboard/settingsrow; in `eqpage.c` the
`#define`s (BOARD_HEIGHT, CARD_PAD, AXIS_WIDTH, KNOB...) and arithmetic in
`build_board()` were wrapped by hand. Still to check on the simulator/hardware.

## Addons: no limit, lazy icons (2026-12-06)

`ADDON_MAX` (was 16) removed. The registry is dynamic: `slots` is an array of pointers,
each slot `calloc`ed one at a time and never moved (tiles hold pointers to it:
`slot->action`, `icon_user`). The scan reads the folder, sorts names
(`strcasecmp`) and reads manifests; the only ceiling is `calloc/realloc`
("out of memory for the registry" in the log). `info` is a separate array for
`slot_count`; `addon_get()` returns NULL if it could not allocate it.
Pages (`music/more/streaming/wireless`) no longer hold `builtin+ADDON_MAX`
on the stack: `calloc(builtin + addon_count())`, `gridpage_set_entries`, `free`.
`gridpage` also has no fixed `GRID_ORDER_MAX`: `perm` and `placed` are heap.

Icons: on scan only the name (`icon_remember`), PNG is not read. Decode — on
first tile render, via `lv_async_call`: **you cannot change src during rendering** —
LVGL crashes on `lv_inv_area: Assertion !disp->rendering_in_progress`
(`gridpage` hangs `LV_EVENT_DRAW_MAIN` on the tile image, the hook only queues
the task). Icon cache — FIFO of `ADDON_ICON_CACHE_BYTES` (256 KB, ~11 icons at
21 KB for `SC(111)`); eviction returns the tile to the fallback and nulls
`icon_obj` via `icon_gone` (hook on `LV_EVENT_DELETE` in gridpage), so as not to
touch a deleted object. The source is decoded by stb_image (alpha channel needed —
`png_scaled_decode` gives RGB888 and would lose the transparency of logos), so
the source size is limited by `ADDON_ICON_MAX_SOURCE_PIXELS` 512×512 (check by
header via `stbi_info` before decode: a temporary RGBA of a large image — up to
a megabyte). One PNG is decoded at most once, `icon_failed` prevents
repeated reads of a broken file. Debug: `SONIX_ADDON_DEBUG=1` prints a line
for each cache hit (icon, size, bytes, count).

Tested: host simulator with 64 addons (Section `more`, copies of `addon.so` and
icons) — all 64 in the registry, scroll, indexes of 64 icons decoded lazily,
cache 240,944 B / 11 icons, no asserts; on the device after flashing — 16
addons on the card (more than the old limit) all in the registry, RSS 18.4 MB,
`MemFree` ~0.9 MB, no errors in the log.

By the way: `playerupdate.c` called `sysinfo_os_version()` without `#include
"src/system/device/sysinfo.h"` — the MIPS toolchain forgave this, host-GCC fell on
implicit declaration. Added the include.

## `adb reboot` does not work on this device, `adb shell reboot` does

`adb reboot` answers `reboot failed: Bad address` (adbd cannot pull
`/sbin/reboot` through its path), the device does not reboot. `adb shell reboot` works —
immediately rc=0, adbd returns after ~60 s.

Replacing the binary on 2026-12-06 followed the recipe above: `adb push` to
`/data/sonix_player.new` (7.1 MB), backup `/data/sonix_player.prev`, `rm` +
`cp` onto `/` with 6.5 MB free — UBIFS fit 7.1 MB and left 2.2 MB.
Checking that the new binary is the one running: `/proc/<pid>/exe` without
`(deleted)` (the old inode was held by the process) and the line `player: version` in
`/mnt/sd_0/.local/sonix_player.log`; the docker build writes `1.3.3/unknown`,
because the container does not see tags (`VERSION_OVERRIDE` — packer only).

## Two upstream branches that are dead in this port

- **Image OTA (`ota.c`) is unreachable.** `fwupdate.c:show_choice()` right after
  `set_button(...)` does `return;`, so `online_clicked()` (upstream
  GitHub OTA `.upt`) is not called, and "Via internet" goes to
  `player_online_clicked()` → `playerupdate.c`. Consequence: everything upstream changed
  in `ota.c` (for example, `c0621af Fix sdcard check bug` — card check before OTA)
  does not execute on V3; the player package has its own checks (`install: no card`,
  `cannot write … (is the card full?)`).
- **Developer options → "boot the player copied off the SD card" — no-op.**
  The toggle exists (`src/gui/settings/devoptions.c`, flag `/usr/data/copy-from-sd0`),
  but `launcher/sonix_launch.c` does not read this file (the upstream launcher does),
  so the switch does nothing.

## DSD on V3: DoP impossible, D2P enabled (2026-12-06)

Measured on the device: card 1 has six controls (`AK4493 Gain Control`,
`AK4493 Soft Mute`, `Digital Filter`, `Left`, `Right`), no `DOP_EN`;
`hw:1,0` = `S16_LE S24_LE` 8k..768k, `hw:1,1` = only `S16_LE`, no native
DSD formats anywhere. The AK4493 driver enters DSD only at sysclk
2.82..22.58 MHz, and DoP runs at 176.4/352.8/705.6 kHz, i.e. remains PCM.
Stock defaults to DoP too, but it has a D2P fallback (`libdsd2pcm`,
"recover to D2P").

What is now in the port:
- `alsa_dac_has_dop()` (`alsa-controls.c`) — presence of `DOP_EN` via
  `snd_ctl_elem_info`, cached by card name (optical — another card);
- `audio.c`: `output_can_do_dsd()` = not BT and `DOP_EN` present; otherwise DSD goes to
  `decoder_dsd_to_pcm()` (176.4 kHz, 24 bits in S32, the same FIR as for BT) and the
  log gets `audio: DSD goes out as PCM -- … has no DSD mode`;
- `set_dac_dop()` without `DOP_EN` writes nothing and does not lie in the log; on an actual
  write error prints `dac: DoP on|off failed: …`, and does not move `current_dop`
  (DSD volume compensation is then not applied);
- `set_dac_filter()` logs `set dac filter to N` only on a successful write,
  otherwise `dac: cannot set the digital filter to N: …`; the value is not re-read
  — the driver's get is always 0.

Test file: `python3 /tmp/opencode/mkdsf.py out.dsf` (3 s, DSD64, 440 Hz as
1-bit PWM, LSB-first bytes) — only to test the path, not music.

DSD/D2P: after `decoder_dsd_to_pcm()` the stream is already PCM 176.4 kHz, and it must not be
decimated "as for headphones" — the block `dsd_as_pcm && decim_factor == 1` in
`audio.c` computed the factor from `bluetooth_sink_rate()` (0 on wired → 44100), because of
which 176.4k went out at 44.1k. Now this block is only under `output_is_bluetooth()`,
and wired opens as `PCM open on 'hw:1,0': 176400 Hz S24_LE` (verified
2026-12-07, log: `audio: DSD goes out as PCM -- this output's sound card has no
DSD mode`, track `oneshot-dsd64.dsf` sounds like the original FLAC).

Test DSD tools: `/tmp/opencode/pcm2dsf.c` — the only good one
(2nd-order delta-sigma): `ffmpeg -af "volume=0.36,aresample=2822400:
resampler=soxr:precision=28" -f f32le in.f32`, then `pcm2dsf in.f32 out.dsf`;
scale the input to a peak of ~0.24, the modulator clamps at ±0.5. Tone: the same
pcm2dsf on a `sine` source (`volume=0.24`). `/tmp/opencode/mkdsf.py` (1-bit
PWM, carrier 44.1 kHz) is noisy in the audible band — on the device this is heard as
hiss, do not use it for tests.

File manager and DSD extensions: `EXT_AUDIO` in `filespage.c` contains `iso`
and `dsd` only for the icon; in the playback branch a blacklist was added
`EXT_NO_DECODER = {"iso", "dsd"}` — otherwise, after "a tap plays a track" appeared,
these files reached `player_play_file()` and crashed in the decoder. Supported
only `.dsf`/`.dff`; the `.dsd` container is not parsed, SACD `.iso` even less
so (documented in `docs/V3-ANALOG.md`).

## DoP on V3 verified by ear (2026-12-07): the DAC does not decode the markers

Experiment bypassing the player, `aplay` straight to card 1. Key point: the codec is unpowered until
a route is set — `amixer -c 1 cset numid=6 <route>`; without this `aplay`
fails with `write error: Input/output error`, and dmesg has
`I2C_TXABRT_ABRT_7B_ADDR_NOACK`. The 4.4 mm jack — route **3** (3.5 mm — 2,
nothing plugged in — 5); on the wrong route there is silence, and this is easy to take for
a broken format.

- `aplay -D hw:1,0 -f S24_LE -r 176400 -c 2 tone176s24le.raw` (ordinary PCM,
  24 bits in a 4-byte word) — clean 440 Hz tone;
- the same tone packed as DoP (markers 0x05/0xFA in the high byte,
  `dop447.raw`) — **noise**.

So the AK4493 in this mode reads the words as PCM: DoP without switching the codec to
DSD gives exactly noise. Our D2P is the only correct path without driver
support for native DSD. Generators: `/tmp/opencode/mkdop.py` (DSF → DoP raw,
4-byte words), `/tmp/opencode/pcm2dsf.c` (PCM → DSF).

Be careful with `-f s24le` on ffmpeg: it gives 3-byte samples, while `aplay -f S24_LE`
expects 24 bits in a 4-byte word — that produces "noise" from a correct file.

## Why there is no native DSD on V3: the CPU-DAI does not declare the format (disassembly 2026-12-07)

Analysis of stock (`/tmp/opencode/stock-dsd-decompile.md`) closed the question:

- stock `hiby_player` can ask for `SNDRV_PCM_FORMAT_DSD_U32_BE` (**53**):
  `pcm_hw_params` `0x724620`, format table `0x9c87d0`, rate = bitrate/32;
- the AK4493 codec-DAI (`0x80685e78`) and the machine `hw_params` (`0x803ddde8`)
  support DSD: for format 53 they set `sysclk = rate<<5` and call
  `ak4493_set_samplerate` → `ak4493_set_dsdpcm_mode(1)` (register 2 bit 7);
- **but the CPU-DAI `jz-asoc-aic-i2s` (`0x80686114`) declares only
  `S16_LE|S24_LE`** — bit 53 is absent, and this is exactly the mask seen on the device
  for `hw:1,0`. So `HW_PARAMS` with DSD is rejected, and the native path in stock is
  unreachable: only DoP remains (without `DOP_EN` — noise, verified by ear) or D2P
  (`libdsd2pcm.so` + the "DSD Converter" module in stock).
- `DSDMode` in `ot_devices.json` is about the USB gadget
  (`/sys/class/android_usb/f_uac_sa/dsd_native_enable`), unrelated to AK4493.
  The keys `AnalogDsdD2p/Dop/Native` are parsed but only logged; the mode
  in stock is hardcoded to 2 (native) and fails on the CPU-DAI.

If there ever is our own kernel: add `SNDRV_PCM_FMTBIT_DSD_U32_BE` to the
CPU-DAI format mask (`0x806861bc`) — everything else already works. Userspace:
`hw:1,0`, format 53, rate = bitrate/32, raw DSD bytes 4 to a word, big-endian.

## Native DSD on V3: kernel (state 2026-12-07, paused)

Done and verified step by step (reports: `/tmp/opencode/stock-dsd-*.md`):
1. **CPU-DAI format mask** `0x6761c0`: `0x…45 → 0x0020011…45` (bit 53,
   `SNDRV_PCM_FORMAT_DSD_U32_BE`). Check: `dsdprobe2` shows
   `offered formats: 2 6 53`. Works.
2. **Gate `jz_i2s_hw_params`** (`0x3c7ae0`: `sra a0,v1,31 → sra a0,v1,21`;
   `0x3c7ae4`: `andi a0,a0,0x110 → andi a0,a0,1`). Check: `HW_PARAMS with
   format 53: ok`. Works.
3. **CGU clock**: there was no 2,822,400 Hz entry in the table, `cgu_audio_set_rate`
   hit the terminator (`cgu aduio set rate err … sample_rate:2822400`).
   Patch — 24 bytes into the terminator slot of the i2s table (`0x51b700`):
   `{600000000, 2822400, 75, 1993, div 3, 3}`. Check: the CGU error from dmesg
   is gone. Works.
4. **AIC-master — FAILURE.** Patch `0x3c6d40: beq → b` (AIC always master) made
   so that in DSD someone provides the bitclock (in DSD `BICK` on the AK4493 is an input). Result: **all
   PCM sounds distorted** (both `aplay` and FLAC through the player), DSD still silent.
   Rolled back to image `v3-working.upt` (kernel `343273c6…`), where PCM is intact.

What is known about the behavior:
- format 53 without master: `HW_PARAMS ok`, the stream is written, the buffer drains, but
  `jz_i2s_trigger` does not see the bitclock (`wait tansmit fifo under run error`) —
  in the end silence and EIO; the hiss the owner heard was control runs of PCM (formats 2/6) on the DSD file;
- `cannot prepare slave dma` — not about DSD: `jzdma` refuses at ≥128
  periods in the ring; fixed by parameters (period 1024 / buffer 8192);
- width 16 for format 53 — `.bss` (`0x68199c` zeros), data cannot be patched;
- byte order: 53 (U32_BE) is correct; 51 has width 0, 52 is 16-bit;
- the codec switches to DSD (`ak4493_set_samplerate → ak4493_set_dsdpcm_mode(1)`
  at 2,822,400), but there is no way to see this from userspace (no shadow node, no `/dev/i2c`).

Next (next session): master must turn on **only for format 53** —
either a patch in `jz_set_dai_fmt`/machine `hw_params` with a condition on the format (there
`params_format()` is known), or substitute the fmt constant `0x1001` in the machine
`hw_params` (`li a1,4097` @ `0x803dde70`) with the master path only for 53.
Utilities on the device: `/data/dsdprobe2`, `/data/dsdwrite`; on the card —
`ref-oneshot-dsd64.dsf`, `ref-oneshot.flac`, `check441.{wav,flac}`.

### gate5 (2026-12-07): "master only for 53" — also a failure

Patches `0x67199c: 10 10 → 20 20` (width 32) and `0x3c7c78: lw v1,24(sp) → ori
v1,v0,0x4` (master bit in AICFR). Check: **PCM 44.1k S16 crackles**.
Cause: branch `0x803d7b58 bnez v0,…` is selected by `FORMAT.bits[0]`, and for S16_LE
(2) and S24_LE (6) bit 0 is also clear — they go down the same branch where master is now
set. "Format ≥ 32" is the wrong description of the branch.
Rollback: `v3-working.upt` (kernel `343273c6…`). Next, either a real
`format == 53` (injecting 2–4 instructions into a code cave), or master in the machine
`hw_params` inside its DSD branch (`xori …0x35`).

### Outcome on native DSD (2026-12-07): deferred, D2P in the build

gate6 (conditional master via `36(sp)` + width 32) tested: PCM clean,
`HW_PARAMS 53 ok`, `sample_bits 32..32`, `frames 64`, AICFR = `0x070F0855`
(bit 2 set) — but the write still fails in `wait tansmit fifo under run
error` / `Check the audio signals with a oscilloscope??`. So the master bit is not
enough: the clock does not reach the line, another level is needed (BCLK/`AICCR` or the question
"who is master in DSD").

Owner's decision: defer native DSD, D2P in the build (PCM 176.4 kHz).
Image on the device returned to kernel `sonix-packer/kernel/UIMAGE.BIN`
(stock + one MMC-probe byte, uImage `076e657d…`), experimental patches do not go
into the build. All addresses and patches are in the reports `/tmp/opencode/stock-dsd-gate*.md`
and in the sections above; continue from "who gives BICK in DSD".

Rule for release notes (2026-12-07): into the changelog and the tag message goes
only the delta between commits (usually `git diff <previous tag>..HEAD`), not
a description of what was already committed. Check each item for "was/was not"
in the previous tag, otherwise users read a feature list as a change list.

### exports.list: the forgotten step fails the release, not the build (2026-12-07)

CI on tag `0.6.0` failed on `make check-exports`:
`*** ERROR: src/addon/exports.list is stale -- an addon would fail to dlopen()`.
Cause — new public functions (EQ page: `eq_get_band_tenths`,
`eq_response_curve`, `eq_save`, `eq_set_width`, `audio_get/set_bit_perfect`,
`alsa_dac_has_dop`, plus audiobooks). `make target` links with the old list
silently, and the check runs as a separate step.

Remedy: **container only** — `sonix-player/docker/build.sh regen-exports`
(the host `tools/addon_exports.sh` gives a different list: 221/209 against the real
14/2, while the sums match — that very trap from the comment on
`regen-exports` in the Makefile), then `docker/build.sh check-exports` ("the list
matches the player"), rebuild the player and commit the list together with the change. Also recorded in `docs/BUILD.md` and `AGENTS.md`.

### Language strings: each board has its own, V3 inherited Blaze (2026-12-10)

`screensaver_empty_note` in `sonix-packer/assets/BLAZE/.../language/*.ini` promised
"baseline, portrait, no larger than 480x720" — that is the Blaze/R3 Pro II glass; R1 in its
tree has its own 480x800. The player, however, judges the `Screensaver` folder by `cfg->screen_width/height`,
i.e. by the panel (`board.h`: 320x480), `screensaverpics_usable()` requires baseline,
portrait and `width <= 320 && height <= 480`. A 480x720 image is discarded silently, and the
string is the only thing the user sees.

The fix is made in the build, not in the assets: `tools/install_tree.sh` after copying
`assets/BLAZE` rewrites the size in every `$TREE/usr/resource/sonix/language/*.ini`
via the existing `rewrite()` (`Norsk.ini` has the entry "480 x 720", hence the mask with
`[[:space:]]*`), and `verify_image()` in `v3_analog_packer.sh` catches a regression — an image with
`480x720` in any language string will not pass the check. Do not touch `assets/BLAZE`: the same
files go into the Blaze image, where 480x720 is true.

The same text also travels into OTA: `tools/make_payload.sh` (payload for the browser build and
`payload/blobs/assets-*.tar.gz` of the site) copied `assets/BLAZE` as is, so one
fix in `install_tree.sh` was not enough. The replacement was moved into `tools/fix_panel_note.sh
<language directory>`, both scripts call it; verified by building the payload into a temporary tar —
14 ini with 320x480, no occurrences of 480x720, the tar is reproducible (owner 0/0, mtime 0). The update
of the player itself (`make_update_package.sh`) carries only the binary and does not touch language files.

## Updates: path list, phase 0 (2026-12-10)

It was decided that "no garbage remains" does not rest on a table in the binary but on the bundle's
data: the manifest carries `files` (what should be there) and `known` (everything we have ever
shipped), the applier removes `known − files`. The list is one file in the
repository, append-only: `sonix-packer/tools/update-paths.list`.

Phase 0 done: seeded 56 paths (checked against the tree on the device — matched, except
the deliberately excluded `system-info.json`), `tools/update_paths.py`
(`check --against`, `add`, `emit --json`, `diff --tree`), a step in
`.github/workflows/player-package.yml` (monotonicity against the nearest tag
where the file already exists), skill `.opencode/skills/sonix-update/SKILL.md`.

Excluded deliberately, and `check`/`add` verify this: `usr/bin/sonix_player`,
`usr/bin/sonix_launch`, `usr/bin/sonix_player.sh`, `etc/init.d/**`,
`usr/resource/sonix/components/system-info.json` (the two identity strings in it are edited by
the applier in place). The three board names are not interchangeable:
`BOARD=tempotec_v3` (make), `BOARD_ASSET=V3ANALOG` (assets), `BOARD_ID=v3_analog`
(manifest); `make -s print-version BOARD=v3_analog` gives `unknown/…`.

## Component bundle: implemented and tested on the device (2026-12-10)

Scenario 2 works end-to-end. Device: two hops (v1 package → player with the
applier, then the bundle), then ordinary OTA.

What appeared:
- `sonix-player/src/system/device/bundle.{c,h}` — applier: manifest v2
  (`kind: components`, `files`, `known`), archive digest check, staging to the
  card, target backup, per-file replacement, removal of `known − files`, writing
  `assets_version`, trial marker `/data/components.trial`, rollback by it, commit from
  `playerupdate_mark_healthy()`.
- `playerupdate.c` — reads both kinds of manifest, for a bundle writes `bundle.sha256` and
  `bundle.path`; `PACKAGE_MANIFEST_MAX` raised to 256 KB (on the heap, not on the stack);
  `player.prev` now survives commit — it is the manual way back.
- `sonix-player/tools/make_bundle.py` — builds the bundle from `update-paths.list`
  (mode from the file, tar: manifest → sonix_player → files in manifest order).
- `web/lib/install.js` — refusal if the payload carries `480x720` in language strings.
- `scripts/check_languages.py` in CI (`.github/workflows/language-check.yml`); the gaps
  themselves closed: 69 → 0. The key `l'addon %s non è partito: %s` (an Italian
  sentence instead of a key) replaced with `addon_start_failed`.

Pitfalls, each of which cost a separate flash:
- **`storage_sd_root()` is empty at startup** — the card is mounted by a service later, and
  applying has to happen before fonts. `bundle.c` finds the card itself via `storage_sd_root_aliases()`
  and the `<candidate>/sonix` marker.
- **Manifest limit 8 KB** — the component manifest is bigger; the refusal looked like
  "nothing happened".
- **`--install-package` does not copy the archive to `sonix/update.tar`** (only the
  network path does that) — the archive path is now in `bundle.path`.
- **Logging failure**: before the log is wired up, stdout goes to the stamping stream and
  is lost. The applier writes its own `/data/bundle.log`, like the launcher.
- **The package version must be newer than the running one** — otherwise `same` and refusal; during
  tests this looked like "the package does not install".
- Pushing 43 MB takes 7–55 s, after that adb disappears for 1–2 minutes (jzmmc), that is not
  a breakdown.
- The benefit of the `known − files` rule verified: a bundle without `shairport_on.sh` removed
  the file from the device, a full bundle brought it back with mode 1004:1004.

### Bundle fallback path tested on the device (2026-12-10)

Scenario: a bundle with an unreadable `default.otf` → the player applies the set → `fonts_init()`
fails → `park()`. A simple `park()` would accumulate the counter forever (it deliberately never exits),
so `bundle_abort_trial()` was added: the set rolls back immediately, the player exits,
the launcher brings it up again. Device log:

    bundle: applied 56 files, version 1.3.3/0.8.0
    bundle: the set cannot come up, rolling it back now
    sonix_launch: update state lock=1 pending=0
    sonix_launch: rolled back to the previous player

After: the font came back byte for byte (`962c1755…`), trial and staging empty, the binary
rolled back by the launcher, the device came up.

A second defect found by this test: rollback restored files with a hard `0644`
and owner from `copy_file`. Now the mode is taken from the original into the backup and from the backup
on rollback, plus `chown 1004:1004`; verified on `libbluetooth.so.3` (0755).

The bundle builder became stricter: checks the binary version against the manifest (found a real
case of a 0.8.0 manifest with a 0.7.7 binary), derives `assets_version` from the commit date and
set digests, and after writing runs `--check` (order, `files ⊆ known`,
digests, forbidden paths). CI builds the bundle and publishes with `.sha256`.

### CI and browser build tested locally (2026-12-10)

CI run with the same commands in docker (no `act`). Found one real thing:
`check-exports` failed — new public functions `bundle_*` must be in
`src/addon/exports.list` (project rule: the list is regenerated in the container
`docker/build.sh regen-exports` and committed together with the code). After regeneration and
rebuild — `check-exports: the list matches the player`, `check-abi` clean.

Passed: `update_paths.py check`, `check_languages.py` (OK), version/board, semver table,
size gate (7,151,556 against a 13 MB budget), package, bundle (with validation), payload
(it has the fixed text, 26,127,524 B).

The full packer ran from scratch (the `sonix-packer/docker` image built itself): image
`out/v3_analog.upt` 55,889,920 B, `UPDATE.TXT` matches by md5, `verify_image` passed
including the new 480x720 check; `OS_version 1.3.3/8dfba0f8`.

Browser build (`webtest/run.mjs build`): the image builds, in it `320x480`,
`addon_start_failed` in place; two divergences from the reference, both — `system-info.json`
(different input versions, not a defect).

There is no check in the web builder and there should not be one (owner's decision): it does not check
our pack, all checks are in CI. If 480x720 leaks into the payload, the builder will build the
image as is and it will break on the screen — instead, the CI step after `make_payload.sh`
fails if the archive's language files still contain `480x720`. Tested on both
archives: the fresh one passes, the old one is caught.

### First real OTA: 0.6.0 -> 0.7.0 (2026-12-10)

The device was put onto the genuine release `1.3.3/0.6.0` (package from tag 0.6.0, manually
via `player.new` + `player.sha256` + `pending`, because the normal install
refuses "older"). Then update via the index:

- `index.json` of the latest release: `version 1.3.3/0.7.0`, `package …tar`, `size 7168000`,
  `sha256 42e064b2…`;
- on the device after the update: `strings /usr/bin/sonix_player` -> `1.3.3/0.7.0`,
  binary md5 `7f70cc58…` matched the `sonix_player` member from the downloaded release tar;
- `/mnt/sd_0/sonix/player.prev` = md5 `b0655331…`, that is exactly the 0.6.0 binary (manual rollback);
- staged files and `/data/update.lock` removed, in the launcher log
  `update state lock=0 pending=1 -> installed the new player`.

By the way: busybox `wget` on the device does not do https (`can't execute 'ssl_helper'`);
the network is checked only by the player itself (`tls.c`). Wi-Fi was brought up by hand
(`/sbin/wifi_on.sh`, `udhcpc -i wlan0`), after which the device rebooted on its own.

In release 0.7.0 `sonix-bundle-v3_analog.tar` (42,823,680 B) with `.sha256` was also published —
the CI step from this branch worked. But the index does not offer the bundle yet: delivery of
components over the network is the next step.

### Component delivery via the index: code exists, no network (2026-11-12)

`index.json` now carries `components` (built from the fragment of
`make_update_package.sh`, the field is written when `BUNDLE` is passed; empty — `null`,
and jq drops it). The player parses the entry in `updateindex_parse()`
(`src/system/device/updateindex.c`, split out for testability) and, if a bundle
is present, downloads it instead of the package: `playerupdate_remote_install()` substitutes url/
sha/size and goes the same way (download to `sonix/update.tar`, digest check,
staging the binary, `bundle.path`/`bundle.sha256`). The size in the card shows what is being
downloaded, i.e. the bundle.

Tested: `tools/updateindex_test.c` — 8 cases (package, bundle with url, bundle without
url, bundle without digest, foreign board, entry without digest, non-JSON, without
`devices`); in CI as a separate step. Build, `check-exports` (list regenerated:
`updateindex_parse`), `check-abi` — clean.

**Not tested**: downloading the bundle over the network and applying it after a reboot. Reason:
the host and player are on the same network, but the access point isolates clients (ping and TCP between
192.168.1.131 and 192.168.1.124 do not go), public file hosts are unreachable or
too slow, and there is no GitHub release with the new index yet. This is the first test
after 0.7.1 is published: a device on 0.7.0 should get the bundle and apply it.

Android/network: `wget` on the device has no https (`ssl_helper` missing), the player uses its own
`tls.c`; `wpa_supplicant` dies if its control socket is touched by hand —
bring up Wi-Fi only with `/sbin/wifi_on.sh` + `udhcpc`.

The bundle now: 42,813,440 B (56 files, uncompressed tar). Of which fonts 24.4 MiB,
libraries 5.2, programs 1.7, images/databases 1.5, languages 1.0, other 0.2, binary
7.15. If the weight starts to get in the way — reduce at the expense of fonts (ship them separately) or
compression (stream unpacking to the card, player memory not involved).

### Components over the network tested end-to-end (2026-12-11)

Release 0.7.0 (reissued, with `components` in the index) against a device on
`1.3.3/0.6.99` (local build with component parsing, version older than the release):

- `--update-from-index` -> index over https, the `components` entry selected,
  bundle downloaded to `/mnt/sd_0/sonix/update.tar` (42,823,680 B, exactly the asset size),
  digest compared with the index, then `player.new`, `pending`, `bundle.path`,
  `bundle.sha256`;
- reboot -> launcher swapped the binary, player applied the set:
  `bundle: applied 56 files, version 1.3.3/0.7.0, assets 2026.12.11.71acc5b8`;
- after commit staging is empty, `player.prev` stayed, trial and lock cleared;
- contents compared with the release bundle: `English.ini`, `libbluetooth.so.3`,
  `bluealsa`, `default.otf` — MATCH; `assets_version` written into the image.

By the way, two defects:
- `[update] index_url` left in `/data/device_config.ini` from a local
  test led the update to a dead host — this is now checked first;
- CLI modes lost the last log line (relay did not have time to write it on exit):
  added `atexit(logging_flush)` in `logging_init`. Without it the reason for the update
  refusal is not visible at all.

### One artifact: bundle inside the package, tested from 0.6.0 (2026-12-11)

Owner's decision: one file per release, no second bundle and no `components` field
in the index. Plan — `.opencode/plan-single-bundle.md`.

Done: `embed_bundle.py` embeds `bundle.json` + 56 files after the binary;
`make_update_package.sh` calls it with `BUNDLE=`; the player downloads exactly
`package` again, parsing `components` from the index removed; `bundle.c` reads the embedded
archive (manifest → sonix_player → bundle.json → files); CI builds the bundle into a
temporary file and embeds it, there is no separate asset any more.

Two bugs found by testing on the device (both fixed in the same pass):
- `bundle_apply_staged` required `bundle.sha256`, which the embedded archive does not
  have → "nothing staged", the set was silently discarded at commit;
- with the embedded archive the code skipped "binary" a second time and went into an error, but
  the success flag was already set → the log lied `applied 56 files`, having written nothing.
  Now errors set `failed`, and `bundle.sha256` is an optional sidecar.

Check: genuine `0.6.0` (ticket from release 0.6.0) + old `480x720` texts →
one `--install-package` (42,813,440 B) → reboot → `1.3.3/0.7.2`, all checked
files (languages, font, `libbluetooth`, `bluealsa`, `bluetoothd`, `main.conf`)
matched the archive by sha256, modes 0755/0644, owner 1004:1004, `assets_version`
written, staging empty, `player.prev` = 0.6.0.

### Upstream v1.3.4 (2026-12-26)

Merge `v1.3.4` (`04680a1`, 9 December) into branch `upstream-1.3.4`, 13 conflicts in
13 files; build and `check-abi` clean, `check-exports` regenerated, image
built and verified (`1.3.4/<dirty>`, before commit/tag).

What came: pull-to-check gesture (`gui/shell/pulldown.c/h`, `library_check_now`),
generalized `settingsrow_toggle_expandable/expanded`, standby slider up to 720 min,
Norwegian layout, tag `PART`, `MAX_FREEFORM` 64, shuffle on xorshift64.

How it was resolved (for the future):
- Last.fm in v1.3.4 is turned back on by upstream (`main.c`, `musicsettings.c`,
  `lastfm_init()`), for us it stays an addon: three files (`lastfm.c/h`,
  `lastfmsettings.c`) deleted (modify/delete), lines in `main.c` and
  `musicsettings.c` removed, `FEATURES.md` marked as an addon.
- `settingsrow.c`: you cannot take `--theirs` wholesale — our port has changes in `make_slider`/
  `make_ticks` (`theme_inset_slider_knob`, `theme_slider_knob_half`,
  `built_sliders` + delete-cb). Took our HEAD and manually carried over three hunks
  of upstream (overflow visible; generic expand; `content` container in
  toggle_slider), wrapping the numbers in `SC()`.
- `pulldown.c`: `PULL_START_PX`/`PULL_MAX_PX`/`PULL_DISC_SIZE` in `SC()`,
  `icons.h` replaced with `icons_select.h`. There are no new icons in v1.3.4 —
  `icons_small.c` did not have to be regenerated.
- Languages: three-way merge-file (base v1.3.3:R3PII, theirs v1.3.4:R3PII) —
  one conflict in `Japanese.ini` (`musicsettings_detect_changes_note`, took
  upstream). Keys missing 0, duplicates 0, extra 31 — our V3 strings;
  `scripts/check_languages.py` OK.
- Upstream renamed `check_languages.py` to `tools/check-languages.py`;
  git treated this as a rename and ours as `scripts/check_languages.py`; our workflow
  (`language-check.yml`) was kept ours, the file `scripts/check_languages.py`
  restored, both are present (contents identical).
- `README.md`, `.github/workflows/language-check.yml`,
  `sonix-packer/sonix_firmware_packer.sh` — `--ours` (upstream has its own version of the
  packer with `RELEASE_BUILD`/dev suffix; the hunk in it is resolved with our text).
- `exports.list` regenerated inside docker: + `library_check_now`,
  `pulldown_active/attach/set_enabled`, `settingsrow_toggle_expandable/expanded`;
  − `settingsrow_toggle_slider_expanded` (removed by upstream; addons, if they called
  it, will get undefined on dlopen — check when updating addons).
- `OS_version` in `system-info.json` = `1.3.4`; `docs/V3-ANALOG.md` — Upstream
  base v1.3.4.

### Books removed from the firmware, SD card port from Ribbon-UI (2026-12-26)

**Books.** The "books" tile is gone from More; the e-book subsystem is removed from the tree
entirely (`src/gui/ebook/`, `src/system/ebook/`), `ebookpage_init`/`ebookreader_init`/
`ebooksettings_init`/`ebookmarkspage_init` removed from `gui.c`, `config_ebook_store()`
and `ebook_config.ini` — from `config.c/h`, `main.c` and `factoryreset.c`. The `ebook*` keys
in languages and icons `icon_ebook_*`/`icon_menu_books` stayed (harmless;
`audiobookextras.c` uses `ebookmarks_*`/`ebookreader_bookmark_saved`).
`filespage.c` still draws the icon for `.epub`.

**SD card (port from Drane22/Ribbon-UI, GPLv3):**
- `system/device/fatcheck.c/.h`, `cardtest.c/.h` — taken from Ribbon-UI as is
  (their own lost-cluster checker for FAT32/exFAT; 16 MB test). Ribbon host test
  `tests/fatcheck_tests.c` run by hand: gcc + fatcheck.c, host with dosfstools
  and exfatprogs, PASS (`FAT32 and exFAT lost-cluster check, guard and repair passed`).
- `system.c/.h`: `storage_probe_unclean()` (dirty flag of the boot sector
  FAT16/FAT32/exFAT), `storage_card_unclean/fstype/usable`,
  `storage_check_supported/card` (unmount → count_tree → fatcheck_run → mount),
  `storage_format_supported/card` (`/bin/mkfs.fat -F 32 -n SONIX`, fallback paths
  `/bin/mkfs.vfat`, `/sbin/mkdosfs`), `storage_format_active`. Handover from Ribbon
  not taken. Important: `storage_probe_unclean(device)` is called in the
  "card already mounted" branch too (`mount_sd`), otherwise on V3 `card_fs` stays OTHER and
  Check/format/state do not work — on V3 the card is almost always mounted before the player
  starts.
- `gui/settings/cardpage.c/.h`: Used/Free/File system/State + unclean note, Check
  card (read → confirm → repair), Speed test, Format card (2 confirmations,
  battery >=30% or charging — `battery_ok()` locally in cardpage, analogous to
  `systempage`). The `cardpage_screen` screen is created in `gui.c` (otherwise
  `lv_screen_load: Check failed`). Settings → System line — key
  `system_sd_card` (not `settings_storage`: the screen must say "SD card").
- BLAZE languages: 38 `cardpage_*` keys taken from Ribbon-UI (all 14 languages
  translated there) and appended to the end of the .ini.
- `exports.list` regenerated: + cardtest_run, fatcheck_run, storage_card_*,
  storage_check_*, storage_format_*; − config_ebook_store,
  config_store_move_section.
- Added host `make host`: on the host the storage layer looks at `/mnt/sd_0`, not
  at `SONIX_SD_ROOT` (that is only for the browser), so the SD card page in the
  simulator shows "No card"; on the device — the real card.
- **Not tested on the device**: dirty flag on the 3.10 kernel, mkfs.fat from the player,
  fatcheck on a live card, scrolling the long Storage page (it has more lines).

### Proxy connector for addons (as part of API 2, 2026-12-27)

A shared (not WG-specific) SOCKS5 hook was added to the player for the HTTP layer:
`http_proxy_set("socks5://host:port")` / `http_proxy_clear()` / `http_proxy_active()`
(`src/system/net/http.c`, `socks5.c/h`). It acts at the single point of the player's outbound TCP —
`connect_to()` in `http.c`: when the proxy is active and the host is not
local (loopback/`.local` go direct) the connection uses SOCKS5
CONNECT, the name is passed as ATYP 3 (resolved by the proxy, important for regions), TLS/SNI
and redirects do not change. Proxy refusal — error `http_proxy_failed`, no falling back
directly (fail closed). The setting is runtime-only: the addon sets it on tunnel start,
`stop()` calls `http_proxy_clear()`. `SONIX_ADDON_API` stays 2 —
structures did not change, exports are additive. Host test: `tools/socks5_test.c`
(gcc + socks5.c, PASS).

### Proxy key in the status bar (2026-12-27)

`topbar.c`: icon `icon_vpn_status` (key-round SVG `assets/icons/vpn-status.svg`,
26 px → 17 px in the small set) in the left group right after `play_icon`, before
library/sonixlink; visible when `http_proxy_active()`, polled in
`topbar_refresh_radios()` (2 s radio timer, the function is already exported — an addon
can call it right after `http_proxy_set/clear`). The icon was added to
`tools/svg_to_lvgl.py` and regenerated only with `--small-only` (its policy:
we do not touch `icons.c`); it is included in tinted_icons. Verified in the simulator via an
LD_PRELOAD hook calling `http_proxy_set`.

### Service registry: yandex/zvuk cut off at 10 declared (2026-12-27)

`SERVICE_MAX` was 8 and served both `declared[]` and `open_services[]`; actual
services are already 8 (piped,qobuz,soundcloud,spotify,subsonic,tidal,yandex,zvuk),
plus addonstore/gearboy with owns_paths/cache_path -> declared overflowed onto
yandex/zvuk. Fix: `SERVICE_MAX 16` (open), `DECLARED_MAX 32` separately
(service.c), and `slot_read` registers declared also with just one `cache_path`
(without `owns_paths` — so app addons are not counted as service tracks). The
addonstore/gearboy manifests can keep owns_paths, but it is cleaner to drop owns_paths and
keep cache_path.

### Docker build in a git worktree and version (2026-12-27)

In a worktree `.git` is a file pointing outside the repository directory. Previously
`docker/build.sh` mounted only the working tree, `git` in the container answered
`not a git repository`, the Makefile took `BUILD_VERSION := <base>/unknown`, and
`make_bundle.py` with the version from `make print-version` refused
`does not carry the version ...`. Now `build.sh` mounts the git common dir
if it is outside the tree (`git rev-parse --git-common-dir`), and the versions match.

### Addon API: 2 main, 1 accepted with a warning (2026-12-27)

`SONIX_ADDON_API` = 2, but `addon.c` accepts a manifest with `api: 1` and calls
entry/stop/service with the number from the manifest. Warning
`addon_api_old_warning` is shown as a toast each time an API 1 addon is opened
(key added to all 42 language files of the three trees). API 1 and 2 differ
only in the number: the `addon.h`/`addon_service.h` structures did not change; addons
that called removed exports (`settingsrow_toggle_slider_expanded`,
`config_ebook_store`, `config_store_move_section`) still need a rebuild.

### Safe card removal (2026-12-28)

`storage_eject_card()` (`system.c`) — the same teardown as power-off: stop
playback, close DB/addons/logs, `sync()`, `umount()` (on EBUSY — remount
read-only). `card_ejected` is held by the supervisor and add/insert events from remount,
reset on remove/add uevent. On the Settings → System → SD card page —
the line "Safely remove card" with confirmation, work in a separate thread and
state "Safe to remove"; keys `cardpage_eject*` and `cardpage_state_ejected`
added to 14 BLAZE languages. `exports.list` supplemented with `storage_card_ejected`,
`storage_eject_card`, `storage_eject_supported`. Next release after 0.7.0 —
**0.8.0** (not 0.7.x); tag `0.8.0` is placed after the merge commit.

### OTA on a clean 0.7.0 image: comma in system-info (2026-12-28)

Tested on the device: image `1.3.3/0.7.0` (build `111220260123`) + package
`1.3.4/0.7.0-dirty`. The applier inserted `"assets_version"` before `}` without a comma
if the field was not there yet — `system-info.json` became invalid JSON (the 0.7.0 image
did not contain it, so the bug surfaced only on a clean image; previous
applies went through the value-replacement branch). Fixed in `identity_write()`
(`bundle.c`): trim before `}`, comma if needed. Retest after the
fix: JSON valid, 56 files match by sha/size/mode, the binary
replaced, staging cleared. Snapshot: `/tmp/opencode/device-snapshots/after-ota-fixed/`.
