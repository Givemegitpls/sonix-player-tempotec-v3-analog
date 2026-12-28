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

## http: медиа-прокси отвечает 206 на весь файл (2026-12-06)

`stream_open_once()` в `src/system/net/http.c` принимал только `status == 200`.
Прокси перед медиа отвечает `206 Partial Content` с
`Content-Range: bytes 0-<last>/<total>` даже когда диапазон никто не просил:
он зашит в сам URL, который отдаёт API. Итог — `http_stream_open()` возвращал
false, вызывающий (у аддона piped это `pplay.c`) удалял недокачанный файл и
молчал: ни строки в логе, ни сообщения на экране.

Правка: 206 принимается, когда `Content-Range` начинается с `bytes 0-` (или
заголовка нет); 206 с началом не с нуля по-прежнему отвергается, потому что это
кусок файла, а не файл. Правка лежит в дереве `sonix-player/src/system/net/http.c`
незакоммиченной; бинарник с ней проверен: файл скачивается целиком.
`http_get()` не тронут — API и обложки приходят с 200.

## mp4.c не знает фрагментированного MP4 (2026-12-06)

`src/system/decode/mp4.c` читает обычные `stts/stsz/stco` и на файле, где таблиц
сэмплов нет (маленький `moov` + `moof`/`mdat`, то есть DASH-дорожка), говорит
`is not an MP4 with audio we know how to play`, после чего `Audio: Failed to open
decoder` и трек стоит. Так сейчас выглядит любой современный Piped: он отдаёт
раздельные дорожки, `itag 18` (muxed) не предлагает.

Чтобы это играло, нужен индекс фрагментов в `mp4.c`: `mvex/trex` для значений по
умолчанию, затем `moof`/`traf`/`tfhd`/`tfdt`/`trun`, из них
`frame_location()/frame_time()/frame_at_time()/mp4_audio_frame_count()`;
размеры сэмплов читать лениво, как сейчас `stsz`. Незавершённый хвост (файл ещё
докачивается) — индексировать только целые фрагменты. Оценка ~250-350 строк;
аудиокниги и ALAC идут по обычным таблицам и не затрагиваются.

## WebP обложек нет (2026-12-06)

Прокси инстансов отдаёт обложки как `image/webp` (`/vi_webp/...`, и на запрос
`.jpg` тоже). Плеер декодирует JPEG/PNG/GIF: `LV_USE_LIBWEBP` выключен
(`lv_libwebp.o` — заглушка 48 байт), libwebp в тулчейне не собран. Включается
только сборкой libwebp под mipsel (тем же путём, что freetype/opus) плюс
кандидаты в `albumart`/`cover`.

## Файловый менеджер включает треки (2026-12-06)

Референс — аддон `files` из `../sonix-player-addons/files/`: это копия
`src/gui/library/filespage.c` (и `imageview`/`textview`) с одной добавленной
веткой в `row_clicked_cb`. Перенесено в прошивку той же правкой: тап по
`EXT_AUDIO`/`EXT_AUDIOBOOK` зовёт `player_play_file(file)` (очередь — папка,
как у браузера) и `switch_screen(player_screen)`. `player.h` и `switcher.h`
в `filespage.c` уже были подключены — сборка правок не потребовала.

## Backport v1.3.3: upstream moved, ancestry repaired (2026-12-06)

Апстрим переехал: `Jepl4r/sonix-player` → **`Tartarus6/sonix-player`** (старый
URL отдаёт 404, https и ssh). Теги теперь `v1.3.1`, `v1.3.2`, `v1.3.3`;
последний релиз — `v1.3.3` (`c54f8e4`, 2026-11-26), тег `1.3.0` (`a488e25`)
остался предком.

Родство было потеряно ребейзом: коммит `16a3d3a` «Merge tag 1.3.0» не имел
`1.3.0` родителем, его дерево совпадало с настоящим merge `def9232` (ветка
`upstream-1.3.0`) везде, кроме одного бинарника. Починили один раз, без
переписывания: `git merge -s ours 1.3.0` (дерево не меняется, добавляется
второй родитель), затем `git merge --no-ff v1.3.3`. После этого база мержа —
`1.3.0`, и приехали ровно 73 коммита (112 файлов, +20k/−1.1k), 13 конфликтных
файлов. Историю апстрима больше не ребейзить.

Что пришло: редизайн графического EQ (`gui/audio/eqpage.c`, `eq.c/h` на
tenths и ширине полос), японская клавиатура кана/кандзи (`system/input/
kana.c`, `jpdict*.c`, `kblayout.*`), ListenBrainz (`system/listenbrainz/`,
`gui/settings/listenbrainzsettings.c`), иврит (шрифты + `fonts.c`),
Norsk/Ukrainian, обложки грузятся раньше, `playcount.c` теперь сам тикает.

Решения по конфликтам: `README.md` и `sonix_firmware_packer.sh` — наши;
`eqsettings.c` — апстрим (страница уехала в `eqpage.c`, наша `build_eq_page`
удалена); `quickpanel.c` — апстрим (bit-perfect гасит кнопки) + наш индикатор
громкости L/M/H; `medialist.c` — наш `row_update_quality(index)` + длительности
апстрима; `musicsettings.c` — апстрим-структура, наши `build_filter_page`
(AK4493) и трёхпозиционная громкость (pills при `gain_level_count()==3`)
пересажены в его `musicsettings_init()`.

Last.fm выкинут из прошивки (уедет в аддоны отдельной задачей): удалены
`system/lastfm/` и `gui/settings/lastfmsettings.*`, убраны хуки из
`playcount.c`/`main.c`/`power.c`. ListenBrainz остался. Общий `playcount`
апстрима звал `lastfm_note_play()`, которого в нашем старом коде не было —
поэтому удаление было дешевле моста.

Отложено (не сделано): ленивая сборка клавиатуры. Раньше `kb_build()` строил
~150 объектов при первом показе; в v1.3.3 `keyboard_create()` строит всё
сразу, и наш `kb_build`/`kb_tray_shown`/caret-gating по `shown.h` потеряны
(файл взят из апстрима целиком). Вернуть отдельной правкой наверх нового
`keyboard_create()`, если память/старт начнут жать.

Языки: трёхсторонний merge `R3PII` (1.3.0→v1.3.3) в `assets/BLAZE`; добавили
`Norsk.ini`/`Ukrainian.ini` и дописали им 28 fork-ключей английским текстом.
`scripts/check_languages.py` из v1.3.3 оставлен, но `.github/workflows/
language-check.yml` удалён: он краснеет на уже существующих дырах в R1/R3PII.
Ивритские шрифты скопированы в `assets/BLAZE/.../fonts/`.

Масштаб: `scale_gui.py --write` прошёлся по eqpage/eqsettings/
listenbrainzsettings/keyboard/settingsrow; в `eqpage.c` вручную обёрнуты
`#define` (BOARD_HEIGHT, CARD_PAD, AXIS_WIDTH, KNOB...) и арифметика в
`build_board()`. Осталось проверить на симуляторе/железе.

## Аддоны: лимита нет, иконки ленивые (2026-12-06)

`ADDON_MAX` (было 16) убран. Реестр — динамический: `slots` — массив указателей,
слот `calloc` по одному и никогда не переносится (плитки держат в него
указатели: `slot->action`, `icon_user`). Скан читает папку, сортирует имена
(`strcasecmp`) и читает манифесты; единственный потолок — `calloc/realloc`
(«out of memory for the registry» в логе). `info` — отдельный массив под
`slot_count`; `addon_get()` возвращает NULL, если его не удалось выделить.
Страницы (`music/more/streaming/wireless`) больше не держат `builtin+ADDON_MAX`
на стеке: `calloc(builtin + addon_count())`, `gridpage_set_entries`, `free`.
`gridpage` тоже без фиксированного `GRID_ORDER_MAX`: `perm` и `placed` — heap.

Иконки: на скане только имя (`icon_remember`), PNG не читается. Декод — при
первой отрисовке плитки, через `lv_async_call`: **во время отрисовки менять src
нельзя** — LVGL падает на `lv_inv_area: Assertion !disp->rendering_in_progress`
(`gridpage` вешает `LV_EVENT_DRAW_MAIN` на картинку плитки, хук только ставит
задачу). Кэш иконок — FIFO на `ADDON_ICON_CACHE_BYTES` (256 КБ, ~11 иконок по
21 КБ на `SC(111)`); вытеснение возвращает плитке fallback и обнуляет
`icon_obj` через `icon_gone` (хук на `LV_EVENT_DELETE` в gridpage), чтобы не
трогать удалённый объект. Источник декодируется stb_image (нужен альфа-канал —
`png_scaled_decode` отдаёт RGB888 и потерял бы прозрачность логотипов), поэтому
размер источника ограничен `ADDON_ICON_MAX_SOURCE_PIXELS` 512×512 (проверка по
заголовку через `stbi_info` до декода: временный RGBA большой картинки — до
мегабайта). Один PNG декодируется максимум раз, `icon_failed` предотвращает
повторные чтения битого файла. Отладка: `SONIX_ADDON_DEBUG=1` печатает строку
на каждое попадание в кэш (иконка, размер, байты, число).

Проверено: хост-симулятор с 64 аддонами (Section `more`, копия `addon.so` и
иконки) — все 64 в реестре, скролл, индексы 64 иконок декодированы лениво,
кэш 240 944 Б / 11 иконок, ассертов нет; на устройстве после прошивки — 16
аддонов на карте (больше старого лимита) все в реестре, RSS 18.4 МБ,
`MemFree` ~0.9 МБ, ошибок в логе нет.

Попутно: `playerupdate.c` звал `sysinfo_os_version()` без `#include
"src/system/device/sysinfo.h"` — MIPS-тулчейн это прощал, host-GCC падал на
implicit declaration. Добавлен include.

## `adb reboot` не работает на этом устройстве, `adb shell reboot` работает

`adb reboot` отвечает `reboot failed: Bad address` (adbd не может дёрнуть
`/sbin/reboot` через свой путь), устройство не перезагружается. Работает
`adb shell reboot` — сразу rc=0, adbd возвращается через ~60 с.

Замена бинаря 2026-12-06 прошла по рецепту выше: `adb push` в
`/data/sonix_player.new` (7.1 МБ), бэкап `/data/sonix_player.prev`, `rm` +
`cp` на `/` при 6.5 МБ свободных — UBIFS уложил 7.1 МБ и оставил 2.2 МБ.
Проверка того, что работает именно новый бинарь: `/proc/<pid>/exe` без
`(deleted)` (старый inode был занят процессом) и строка `player: version` в
`/mnt/sd_0/.local/sonix_player.log`; сборка из docker пишет `1.3.3/unknown`,
потому что контейнер не видит тегов (`VERSION_OVERRIDE` — только у упаковщика).

## Две апстримные ветки, которые в этом порте мертвы

- **OTA образа (`ota.c`) недостижима.** `fwupdate.c:show_choice()` сразу после
  `set_button(...)` делает `return;`, поэтому `online_clicked()` (апстримный
  GitHub-OTA `.upt`) не вызывается, а «Via internet» идёт в
  `player_online_clicked()` → `playerupdate.c`. Следствие: всё, что апстрим менял
  в `ota.c` (например, `c0621af Fix sdcard check bug` — проверка карты перед OTA),
  на V3 не исполняется; у пакета плеера свои проверки (`install: no card`,
  `cannot write … (is the card full?)`).
- **Developer options → «boot the player copied off the SD card» — no-op.**
  Тумблер есть (`src/gui/settings/devoptions.c`, флаг `/usr/data/copy-from-sd0`),
  но `launcher/sonix_launch.c` этот файл не читает (апстримный лаунчер читает),
  так что переключатель ничего не делает.

## DSD на V3: DoP невозможен, включён D2P (2026-12-06)

Измерено на устройстве: у карты 1 шесть контролов (`AK4493 Gain Control`,
`AK4493 Soft Mute`, `Digital Filter`, `Left`, `Right`), `DOP_EN` нет;
`hw:1,0` = `S16_LE S24_LE` 8k..768k, `hw:1,1` = только `S16_LE`, нативных
DSD-форматов нигде. Драйвер AK4493 входит в DSD только при sysclk
2.82..22.58 МГц, а DoP идёт на 176.4/352.8/705.6 кГц, т.е. остаётся PCM.
Сток по умолчанию тоже DoP, но у него есть D2P-фолбэк (`libdsd2pcm`,
«recover to D2P»).

Что теперь в порте:
- `alsa_dac_has_dop()` (`alsa-controls.c`) — наличие `DOP_EN` через
  `snd_ctl_elem_info`, с кешем по имени карты (оптика — другая карта);
- `audio.c`: `output_can_do_dsd()` = не BT и есть `DOP_EN`; иначе DSD идёт в
  `decoder_dsd_to_pcm()` (176.4 кГц, 24 бита в S32, тот же FIR, что для BT) и в
  лог пишется `audio: DSD goes out as PCM -- … has no DSD mode`;
- `set_dac_dop()` без `DOP_EN` ничего не пишет и не врёт в лог; при реальной
  ошибке записи печатает `dac: DoP on|off failed: …`, а `current_dop` не
  двигает (компенсация громкости DSD тогда не применяется);
- `set_dac_filter()` логирует `set dac filter to N` только при успешной записи,
  иначе `dac: cannot set the digital filter to N: …`; значение не перечитывается
  — get у драйвера всегда 0.

Тестовый файл: `python3 /tmp/opencode/mkdsf.py out.dsf` (3 с, DSD64, 440 Гц как
1-битный PWM, LSB-first байты) — только чтобы проверить путь, не музыка.

DSD/D2P: после `decoder_dsd_to_pcm()` поток уже PCM 176.4 кГц, и его нельзя
децимировать «как для наушников» — блок `dsd_as_pcm && decim_factor == 1` в
`audio.c` считал фактор от `bluetooth_sink_rate()` (0 на проводе → 44100), из-за
чего 176.4k уезжал в 44.1k. Теперь этот блок только под `output_is_bluetooth()`,
и провод открывается как `PCM open on 'hw:1,0': 176400 Hz S24_LE` (проверено
2026-12-07, лог: `audio: DSD goes out as PCM -- this output's sound card has no
DSD mode`, трек `oneshot-dsd64.dsf` звучит как оригинальный FLAC).

Тестовые DSD-инструменты: `/tmp/opencode/pcm2dsf.c` — единственный годный
(2-й порядок дельта-сигма): `ffmpeg -af "volume=0.36,aresample=2822400:
resampler=soxr:precision=28" -f f32le in.f32`, затем `pcm2dsf in.f32 out.dsf`;
вход масштабировать до пика ~0.24, модулятор clamp-ит на ±0.5. Тон: тот же
pcm2dsf по `sine`-источнику (`volume=0.24`). `/tmp/opencode/mkdsf.py` (1-битный
PWM, несущая 44.1 кГц) шумит в слышимой полосе — на устройстве это слышно как
шипение, для тестов не использовать.

Файловый менеджер и DSD-расширения: `EXT_AUDIO` в `filespage.c` содержит `iso`
и `dsd` только для иконки; в ветке воспроизведения добавлен чёрный список
`EXT_NO_DECODER = {"iso", "dsd"}` — иначе после появления «тап играет трек»
эти файлы доходили до `player_play_file()` и падали в декодере. Поддержаны
только `.dsf`/`.dff`; `.dsd`-контейнер не разбирается, SACD `.iso` — тем более
(задокументировано в `docs/V3-ANALOG.md`).

## DoP на V3 проверен на слух (2026-12-07): ЦАП маркеры не декодирует

Опыт в обход плеера, `aplay` прямо на карту 1. Ключевое: кодек обесточен, пока
не записан маршрут — `amixer -c 1 cset numid=6 <route>`; без этого `aplay`
падает на `write error: Input/output error`, а в dmesg идёт
`I2C_TXABRT_ABRT_7B_ADDR_NOACK`. Разъём 4.4 мм — route **3** (3.5 мм — 2,
ничего не вставлено — 5); на чужом маршруте тишина, и это легко принять за
неисправный формат.

- `aplay -D hw:1,0 -f S24_LE -r 176400 -c 2 tone176s24le.raw` (обычный PCM,
  24 бита в 4-байтовом слове) — чистый тон 440 Гц;
- тот же тон, упакованный в DoP (маркеры 0x05/0xFA в старшем байте,
  `dop447.raw`) — **шум**.

Значит AK4493 в этом режиме читает слова как PCM: DoP без переключения кодема в
DSD даёт именно шум. Наш D2P — единственный корректный путь без драйверной
поддержки нативного DSD. Генераторы: `/tmp/opencode/mkdop.py` (DSF → DoP raw,
4-байтовые слова), `/tmp/opencode/pcm2dsf.c` (PCM → DSF).

Осторожно с `-f s24le` у ffmpeg: он даёт 3-байтовые сэмплы, а `aplay -f S24_LE`
ждёт 24 бита в 4-байтовом слове — на этом получается «шум» из корректного файла.

## Почему нативного DSD на V3 нет: CPU-DAI не объявляет формат (дизасм 2026-12-07)

Разбор стока (`/tmp/opencode/stock-dsd-decompile.md`) закрыл вопрос:

- стоковый `hiby_player` умеет просить `SNDRV_PCM_FORMAT_DSD_U32_BE` (**53**):
  `pcm_hw_params` `0x724620`, таблица форматов `0x9c87d0`, rate = битрейт/32;
- кодек-DAI AK4493 (`0x80685e78`) и машинный `hw_params` (`0x803ddde8`) DSD
  поддерживают: при формате 53 ставят `sysclk = rate<<5` и зовут
  `ak4493_set_samplerate` → `ak4493_set_dsdpcm_mode(1)` (регистр 2 бит 7);
- **но CPU-DAI `jz-asoc-aic-i2s` (`0x80686114`) объявляет только
  `S16_LE|S24_LE`** — бита 53 нет, и это ровно та маска, что видна на устройстве
  у `hw:1,0`. Значит `HW_PARAMS` с DSD отвергается, и нативный путь в стоке
  недостижим: остаётся DoP (без `DOP_EN` — шум, проверено на слух) или D2P
  (`libdsd2pcm.so` + модуль «DSD Converter» в стоке).
- `DSDMode` в `ot_devices.json` — про USB-гаджет
  (`/sys/class/android_usb/f_uac_sa/dsd_native_enable`), к AK4493 отношения не
  имеет. Ключи `AnalogDsdD2p/Dop/Native` парсятся, но только логируются; режим
  в стоке жёстко 2 (native) и падает на CPU-DAI.

Если когда-нибудь будет своё ядро: добавить `SNDRV_PCM_FMTBIT_DSD_U32_BE` в
маску форматов CPU-DAI (`0x806861bc`) — дальше всё уже работает. Userspace:
`hw:1,0`, формат 53, rate = битрейт/32, сырые DSD-байты по 4 в слово, big-endian.

## Нативный DSD на V3: ядро (состояние 2026-12-07, пауза)

Сделано и проверено по шагам (отчёты: `/tmp/opencode/stock-dsd-*.md`):
1. **Маска форматов CPU-DAI** `0x6761c0`: `0x…45 → 0x0020011…45` (бит 53,
   `SNDRV_PCM_FORMAT_DSD_U32_BE`). Проверка: `dsdprobe2` показывает
   `offered formats: 2 6 53`. Работает.
2. **Гейт `jz_i2s_hw_params`** (`0x3c7ae0`: `sra a0,v1,31 → sra a0,v1,21`;
   `0x3c7ae4`: `andi a0,a0,0x110 → andi a0,a0,1`). Проверка: `HW_PARAMS с
   форматом 53: ok`. Работает.
3. **Клок CGU**: записи 2 822 400 Гц в таблице не было, `cgu_audio_set_rate`
   упирался в терминатор (`cgu aduio set rate err … sample_rate:2822400`).
   Патч — 24 байта в слот терминатора таблицы i2s (`0x51b700`):
   `{600000000, 2822400, 75, 1993, div 3, 3}`. Проверка: ошибка CGU из dmesg
   ушла. Работает.
4. **AIC-master — ПРОВАЛ.** Патч `0x3c6d40: beq → b` (AIC всегда мастер) сделан,
   чтобы в DSD кто-то давал битклок (в DSD `BICK` у AK4493 — вход). Итог: **весь
   PCM звучит искажённо** (и `aplay`, и FLAC через плеер), DSD всё равно молчит.
   Откатились на образ `v3-working.upt` (kernel `343273c6…`), где PCM целый.

Что известно про поведение:
- формат 53 без мастера: `HW_PARAMS ok`, поток пишется, буфер уходит, но
  `jz_i2s_trigger` не видит битклок (`wait tansmit fifo under run error`) —
  в итоге тишина и EIO; шипение, которое слышал владелец, было контрольными
  прогонами PCM (форматы 2/6) по DSD-файлу;
- `cannot prepare slave dma` — не про DSD: `jzdma` отказывается при ≥128
  периодах в кольце; лечится параметрами (период 1024 / буфер 8192);
- ширина 16 для формата 53 — `.bss` (`0x68199c` нули), патчить данные нельзя;
- порядок байт: 53 (U32_BE) верен; 51 имеет ширину 0, 52 — 16-битный;
- кодек в DSD переключается (`ak4493_set_samplerate → ak4493_set_dsdpcm_mode(1)`
  по 2 822 400), но увидеть это из userspace нечем (теневого узла нет, `/dev/i2c`
  нет).

Дальше (следующая сессия): мастер должен включаться **только для формата 53** —
либо патч в `jz_set_dai_fmt`/машинный `hw_params` с условием по формату (там
известен `params_format()`), либо подменить константу fmt `0x1001` в машинном
`hw_params` (`li a1,4097` @ `0x803dde70`) на путь мастера только при 53.
Утилиты на устройстве: `/data/dsdprobe2`, `/data/dsdwrite`; на карте —
`ref-oneshot-dsd64.dsf`, `ref-oneshot.flac`, `check441.{wav,flac}`.

### gate5 (2026-12-07): «мастер только для 53» — тоже провал

Патчи `0x67199c: 10 10 → 20 20` (ширина 32) и `0x3c7c78: lw v1,24(sp) → ori
v1,v0,0x4` (бит мастерства в AICFR). Проверка: **PCM 44.1k S16 трещит**.
Причина: ветка `0x803d7b58 bnez v0,…` выбирается по `FORMAT.bits[0]`, а у S16_LE
(2) и S24_LE (6) бит 0 тоже сброшен — они идут по той же ветке, где теперь
ставится мастер. «Формат ≥ 32» — неверное описание ветки.
Откат: `v3-working.upt` (ядро `343273c6…`). Дальше нужен либо настоящий
`format == 53` (инъекция 2–4 инструкций в code cave), либо мастер в машинном
`hw_params` внутри его DSD-ветки (`xori …0x35`).

### Итог по нативному DSD (2026-12-07): отложено, в сборке D2P

gate6 (условный мастер через `36(sp)` + ширина 32) проверен: PCM чистый,
`HW_PARAMS 53 ok`, `sample_bits 32..32`, `frames 64`, AICFR = `0x070F0855`
(бит 2 выставлен) — но запись всё равно падает в `wait tansmit fifo under run
error` / `Check the audio signals with a oscilloscope??`. Значит бита мастерства
мало: клок не доходит до линии, нужен ещё уровень (BCLK/`AICCR` или вопрос
«кто ведущий в DSD»).

Решение владельца: нативный DSD отложить, в сборке — D2P (PCM 176.4 кГц).
Образ на устройстве возвращён к ядру `sonix-packer/kernel/UIMAGE.BIN`
(сток + один байт MMC-опроса, uImage `076e657d…`), экспериментальные патчи в
сборку не идут. Все адреса и правки — в отчётах `/tmp/opencode/stock-dsd-gate*.md`
и в разделах выше; продолжать с «кто даёт BICK в DSD».

Правило для релизных заметок (2026-12-07): в changelog и сообщение тега идёт
только дельта между коммитами (обычно `git diff <предыдущий тег>..HEAD`), а не
описание того, что уже было закоммичено. Каждый пункт проверять на «было/не было»
в предыдущем теге, иначе пользователи читают список фич как список изменений.

### exports.list: забытый шаг валит релиз, а не сборку (2026-12-07)

CI по тегу `0.6.0` упал на `make check-exports`:
`*** ERROR: src/addon/exports.list is stale -- an addon would fail to dlopen()`.
Причина — новые публичные функции (страница EQ: `eq_get_band_tenths`,
`eq_response_curve`, `eq_save`, `eq_set_width`, `audio_get/set_bit_perfect`,
`alsa_dac_has_dop`, плюс аудиокниги). `make target` линкуется со старым списком
молча, а проверка идёт отдельным шагом.

Лечение: **только в контейнере** — `sonix-player/docker/build.sh regen-exports`
(хостовый `tools/addon_exports.sh` даёт другой список: 221/209 против реальных
14/2, суммы при этом совпадают — та самая ловушка из комментария к
`regen-exports` в Makefile), затем `docker/build.sh check-exports` («the list
matches the player»), пересборка плеера и коммит списка вместе с изменением. Записан также в `docs/BUILD.md` и `AGENTS.md`.

### Языковые строки: у каждого борда своя, V3 наследовал Blaze (2026-12-10)

`screensaver_empty_note` в `sonix-packer/assets/BLAZE/.../language/*.ini` обещала
«baseline, portrait, no larger than 480x720» — это стекло Blaze/R3 Pro II; у R1 в его
дереве свои 480x800. Плеер же судит папку `Screensaver` по `cfg->screen_width/height`,
то есть по панели (`board.h`: 320x480), `screensaverpics_usable()` требует baseline,
портрет и `width <= 320 && height <= 480`. Картинка 480x720 отбрасывается молча, а
строка — единственное, что видит пользователь.

Правка сделана в сборке, не в ассетах: `tools/install_tree.sh` после копирования
`assets/BLAZE` переписывает размер в каждом `$TREE/usr/resource/sonix/language/*.ini`
через существующий `rewrite()` (у `Norsk.ini` запись «480 x 720», поэтому маска с
`[[:space:]]*`), а `verify_image()` в `v3_analog_packer.sh` ловит регресс — образ с
`480x720` в любой языковой строке не пройдёт проверку. `assets/BLAZE` не трогать: те же
файлы едут в образ Blaze, где 480x720 — правда.

Тот же текст едет и в OTA: `tools/make_payload.sh` (payload для браузерной сборки и
`payload/blobs/assets-*.tar.gz` сайта) копировал `assets/BLAZE` как есть, поэтому одной
правки в `install_tree.sh` не хватало. Замена вынесена в `tools/fix_panel_note.sh
<каталог language>`, его зовут оба скрипта; проверено сборкой payload во временный tar —
14 ini с 320x480, вхождений 480x720 нет, tar воспроизводим (owner 0/0, mtime 0). Апдейт
самого плеера (`make_update_package.sh`) везёт только бинарь и языковые файлы не трогает.

## Обновления: список путей, фаза 0 (2026-12-10)

Решено, что «мусора не остаётся» держится не на таблице в бинаре, а на данных
бандла: манифест несёт `files` (что должно быть) и `known` (всё, что мы когда-либо
поставляли), применяльщик удаляет `known − files`. Список — один файл в
репозитории, только пополняется: `sonix-packer/tools/update-paths.list`.

Фаза 0 сделана: засев 56 путей (сверен с деревом на устройстве — совпал, кроме
намеренно исключённого `system-info.json`), `tools/update_paths.py`
(`check --against`, `add`, `emit --json`, `diff --tree`), шаг в
`.github/workflows/player-package.yml` (монотонность против ближайшего тега, у
которого файл уже есть), скилл `.opencode/skills/sonix-update/SKILL.md`.

Исключены намеренно, и `check`/`add` это проверяют: `usr/bin/sonix_player`,
`usr/bin/sonix_launch`, `usr/bin/sonix_player.sh`, `etc/init.d/**`,
`usr/resource/sonix/components/system-info.json` (две identity-строки в нём правит
применяльщик на месте). Три имени борда не взаимозаменяемы:
`BOARD=tempotec_v3` (make), `BOARD_ASSET=V3ANALOG` (ассеты), `BOARD_ID=v3_analog`
(манифест); `make -s print-version BOARD=v3_analog` даёт `unknown/…`.

## Компонентный бандл: реализован и проверен на устройстве (2026-12-10)

Сценарий 2 работает end-to-end. Устройство: два прыжка (v1-пакет → плеер с
применяльщиком, затем бандл), затем обычные OTA.

Что появилось:
- `sonix-player/src/system/device/bundle.{c,h}` — применяльщик: манифест v2
  (`kind: components`, `files`, `known`), проверка дайджеста архива, стейджинг на
  карту, бэкап целей, пофайловая замена, удаление `known − files`, запись
  `assets_version`, trial-маркер `/data/components.trial`, откат по нему, коммит из
  `playerupdate_mark_healthy()`.
- `playerupdate.c` — читает оба вида манифеста, для бандла пишет `bundle.sha256` и
  `bundle.path`; `PACKAGE_MANIFEST_MAX` поднят до 256 КБ (в куче, не на стеке);
  `player.prev` теперь переживает коммит — это ручной путь назад.
- `sonix-player/tools/make_bundle.py` — сборка бандла из `update-paths.list`
  (mode из файла, tar: manifest → sonix_player → files по порядку манифеста).
- `web/lib/install.js` — отказ, если payload несёт `480x720` в языковых строках.
- `scripts/check_languages.py` в CI (`.github/workflows/language-check.yml`); сами
  дырки закрыты: 69 → 0. Ключ `l'addon %s non è partito: %s` (итальянское
  предложение вместо ключа) заменён на `addon_start_failed`.

Грабли, каждая из которых стоила отдельной прошивки:
- **`storage_sd_root()` пуст на старте** — карта монтируется сервисом позже, а
  применять надо до шрифтов. `bundle.c` ищет карту сам по `storage_sd_root_aliases()`
  и признаку `<кандидат>/sonix`.
- **Предел манифеста 8 КБ** — компонентный манифест больше; отказ выглядел как
  «ничего не произошло».
- **`--install-package` не копирует архив в `sonix/update.tar`** (это делает только
  сетевой путь) — путь к архиву теперь в `bundle.path`.
- **Провал логирования**: до привязки лога stdout уходит в штампующий поток и
  теряется. Применяльщик пишет свой `/data/bundle.log`, как лаунчер.
- **Версия пакета должна быть новее запущенной** — иначе `same` и отказ; во время
  тестов это выглядело как «пакет не ставится».
- Пуш 43 МБ идёт 7–55 с, после него adb пропадает на 1–2 минуты (jzmmc), это не
  поломка.
- Польза от правила `known − files` проверена: бандл без `shairport_on.sh` снёс
  файл с устройства, полный бандл вернул его с правами 1004:1004.

### Аварийный путь бандла проверен на устройстве (2026-12-10)

Сценарий: бандл с нечитаемым `default.otf` → плеер применяет набор → `fonts_init()`
падает → `park()`. Простой `park()` копил бы счётчик вечно (он намеренно не выходит),
поэтому добавлен `bundle_abort_trial()`: набор откатывается сразу, плеер выходит,
лаунчер поднимает его снова. Лог устройства:

    bundle: applied 56 files, version 1.3.3/0.8.0
    bundle: the set cannot come up, rolling it back now
    sonix_launch: update state lock=1 pending=0
    sonix_launch: rolled back to the previous player

После: шрифт вернулся байт в байт (`962c1755…`), trial и staging пусты, бинарь
откачен лаунчером, устройство поднялось.

Второй дефект, найденный этим тестом: откат восстанавливал файлы с жёстким `0644`
и владельцем от `copy_file`. Теперь режим берётся из оригинала в бэкап и из бэкапа
при откате, плюс `chown 1004:1004`; проверено на `libbluetooth.so.3` (0755).

Сборщик бандла стал строже: сверяет версию бинаря с манифестом (нашёл реальный
случай 0.8.0-манифеста с бинарём 0.7.7), выводит `assets_version` из даты коммита и
дайджестов набора, и после записи прогоняет `--check` (порядок, `files ⊆ known`,
дайджесты, запрещённые пути). CI собирает бандл и публикует с `.sha256`.

### CI и браузерная сборка проверены локально (2026-12-10)

CI прогнан теми же командами в докере (`act` нет). Нашлось одно настоящее:
`check-exports` падал — новые публичные функции `bundle_*` обязаны быть в
`src/addon/exports.list` (правило проекта: список регенерируется в контейнере
`docker/build.sh regen-exports` и коммитится вместе с кодом). После регенерации и
пересборки — `check-exports: the list matches the player`, `check-abi` чист.

Прошли: `update_paths.py check`, `check_languages.py` (OK), версия/борд, semver-таблица,
размерный гейт (7 151 556 при бюджете 13 МБ), пакет, бандл (с валидацией), payload
(в нём исправленный текст, 26 127 524 Б).

Полный пакер отработал с нуля (образ `sonix-packer/docker` собрался сам): образ
`out/v3_analog.upt` 55 889 920 Б, `UPDATE.TXT` сходится по md5, `verify_image` прошёл
включая новую проверку 480x720; `OS_version 1.3.3/8dfba0f8`.

Браузерная сборка (`webtest/run.mjs build`): образ собирается, в нём `320x480`,
`addon_start_failed` на месте; расхождений с эталоном два, оба — `system-info.json`
(разные входные версии, не дефект).

Проверки в веб-сборщике нет и быть не должно (решение владельца): он не проверяет
наш пак, все проверки — в CI. Если в payload просочится 480x720, сборщик соберёт
образ как есть и сломается на экране — вместо этого шаг CI после `make_payload.sh`
падает, если в языковых файлах архива осталось `480x720`. Проверено на обоих
архивах: свежий проходит, старый ловится.

### Первый настоящий OTA: 0.6.0 -> 0.7.0 (2026-12-10)

Устройство поставили на подлинный релиз `1.3.3/0.6.0` (пакет с тега 0.6.0, вручную
через `player.new` + `player.sha256` + `pending`, потому что штатная установка
отказывает «older»). Затем обновление по индексу:

- `index.json` последнего релиза: `version 1.3.3/0.7.0`, `package …tar`, `size 7168000`,
  `sha256 42e064b2…`;
- на устройстве после обновления: `strings /usr/bin/sonix_player` -> `1.3.3/0.7.0`,
  md5 бинаря `7f70cc58…` совпал с членом `sonix_player` из скачанного релизного tar;
- `/mnt/sd_0/sonix/player.prev` = md5 `b0655331…`, это ровно бинарь 0.6.0 (ручной откат);
- staged-файлы и `/data/update.lock` убраны, в логе лаунчера
  `update state lock=0 pending=1 -> installed the new player`.

Попутно: busybox `wget` на устройстве не умеет https (`can't execute 'ssl_helper'`);
сеть проверяется только самим плеером (`tls.c`). Wi-Fi поднимали руками
(`/sbin/wifi_on.sh`, `udhcpc -i wlan0`), после чего устройство само перезагрузилось.

В релизе 0.7.0 опубликованы и `sonix-bundle-v3_analog.tar` (42 823 680 Б) с `.sha256` —
CI-шаг из этой ветки сработал. Но индекс бандл пока не предлагает: доставка
компонентов по сети — следующий шаг.

### Доставка компонентов по индексу: код есть, сети — нет (2026-11-12)

`index.json` теперь несёт `components` (собирается из фрагмента
`make_update_package.sh`, поле пишется, когда передан `BUNDLE`; пустое — `null`,
и jq его выбрасывает). Плеер разбирает запись в `updateindex_parse()`
(`src/system/device/updateindex.c`, выделено ради тестируемости) и, если бандл
есть, качает его вместо пакета: `playerupdate_remote_install()` подменяет url/
sha/size и идёт тем же путём (скачивание в `sonix/update.tar`, проверка дайджеста,
стейджинг бинаря, `bundle.path`/`bundle.sha256`). Размер в карточке показывает
скачиваемое, то есть бандл.

Проверено: `tools/updateindex_test.c` — 8 случаев (пакет, бандл с url, бандл без
url, бандл без дайджеста, чужой борд, запись без дайджеста, не-JSON, без
`devices`); в CI отдельным шагом. Сборка, `check-exports` (список регенерирован:
`updateindex_parse`), `check-abi` — чисто.

**Не проверено**: скачивание бандла по сети и его применение после ребута. Причина:
хост и плеер в одной сети, но точка доступа изолирует клиентов (ping и TCP между
192.168.1.131 и 192.168.1.124 не ходят), публичные файлохранилища недоступны или
слишком медленные, а GitHub-релиза с новым индексом ещё нет. Это первый тест
после публикации 0.7.1: устройство на 0.7.0 должно получить бандл и применить его.

Android/сеть: `wget` на устройстве без https (`ssl_helper` нет), плеер ходит своим
`tls.c`; `wpa_supplicant` умирает, если его контрол сокет потрогать руками —
поднимать Wi-Fi только `/sbin/wifi_on.sh` + `udhcpc`.

Бандл сейчас: 42 813 440 Б (56 файлов, несжатый tar). Из них шрифты 24.4 МиБ,
библиотеки 5.2, программы 1.7, картинки/базы 1.5, языки 1.0, прочее 0.2, бинарь
7.15. Если вес начнёт мешать — уменьшать за счёт шрифтов (возить отдельно) или
сжатия (распаковка потоком на карту, память плеера не задействована).

### Компоненты по сети проверены end-to-end (2026-12-11)

Релиз 0.7.0 (перевыпущенный, с `components` в индексе) против устройства на
`1.3.3/0.6.99` (локальная сборка с разбором компонентов, версия ниже релиза):

- `--update-from-index` -> индекс по https, выбрана запись `components`,
  бандл скачан в `/mnt/sd_0/sonix/update.tar` (42 823 680 Б, ровно размер актива),
  дайджест сверен с индексом, затем `player.new`, `pending`, `bundle.path`,
  `bundle.sha256`;
- ребут -> лаунчер подменил бинарь, плеер применил набор:
  `bundle: applied 56 files, version 1.3.3/0.7.0, assets 2026.12.11.71acc5b8`;
- после коммита staging чист, `player.prev` остался, trial и lock сняты;
- содержимое сверено с релизным бандлом: `English.ini`, `libbluetooth.so.3`,
  `bluealsa`, `default.otf` — MATCH; `assets_version` записан в образ.

Попутно два дефекта:
- `[update] index_url`, оставленный в `/data/device_config.ini` от локального
  теста, уводил обновление на мёртвый хост — теперь это проверяется первым делом;
- CLI-режимы теряли последнюю строку лога (relay не успевал дописать на выходе):
  добавлен `atexit(logging_flush)` в `logging_init`. Без него причина отказа
  обновления не видна вообще.

### Один артефакт: бандл внутри пакета, проверено с 0.6.0 (2026-12-11)

Решение владельца: один файл на релиз, никакого второго бандла и поля `components`
в индексе. План — `.opencode/plan-single-bundle.md`.

Сделано: `embed_bundle.py` вкладывает `bundle.json` + 56 файлов после бинаря;
`make_update_package.sh` вызывает его при `BUNDLE=`; плеер снова качает ровно
`package`, разбор `components` из индекса удалён; `bundle.c` читает вложенный
архив (manifest → sonix_player → bundle.json → файлы); CI собирает бандл во
временный файл и вкладывает его, отдельного ассета больше нет.

Два бага, найденные проверкой на устройстве (оба чинились в этом же заходе):
- `bundle_apply_staged` требовал `bundle.sha256`, которого у вложенного архива
  нет → «nothing staged», набор молча выбрасывался при коммите;
- при вложенном архиве код второй раз пропускал «бинарь» и уходил в ошибку, но
  флаг успеха уже стоял → в логе врало `applied 56 files`, не записав ничего.
  Теперь ошибки выставляют `failed`, а `bundle.sha256` — необязательный сайдкар.

Проверка: настоящий `0.6.0` (билет из релиза 0.6.0) + старые тексты `480x720` →
один `--install-package` (42 813 440 Б) → ребут → `1.3.3/0.7.2`, все проверенные
файлы (языки, шрифт, `libbluetooth`, `bluealsa`, `bluetoothd`, `main.conf`)
совпали с архивом по sha256, режимы 0755/0644, владелец 1004:1004, `assets_version`
записан, staging чист, `player.prev` = 0.6.0.

### Апстрим v1.3.4 (2026-12-26)

Merge `v1.3.4` (`04680a1`, 9 декабря) в ветку `upstream-1.3.4`, конфликтов 13 в
13 файлах; сборка и `check-abi` чисты, `check-exports` регенерирован, образ
собран и проверен (`1.3.4/<dirty>`, до коммита/тега).

Что пришло: жест pull-to-check (`gui/shell/pulldown.c/h`, `library_check_now`),
обобщённый `settingsrow_toggle_expandable/expanded`, слайдер стендбая до 720 мин,
норвежская раскладка, тег `PART`, `MAX_FREEFORM` 64, shuffle на xorshift64.

Как решалось (на будущее):
- Last.fm в v1.3.4 включён апстримом обратно (`main.c`, `musicsettings.c`,
  `lastfm_init()`), у нас он остаётся аддоном: три файла (`lastfm.c/h`,
  `lastfmsettings.c`) удалены (modify/delete), строки в `main.c` и
  `musicsettings.c` убраны, `FEATURES.md` помечен аддоном.
- `settingsrow.c`: нельзя брать `--theirs` целиком — у нас в `make_slider`/
  `make_ticks` правки порта (`theme_inset_slider_knob`, `theme_slider_knob_half`,
  `built_sliders` + delete-cb). Взял наш HEAD и вручную перенёс три хунка
  апстрима (overflow visible; generic expand; контейнер `content` в
  toggle_slider), обернув числа `SC()`.
- `pulldown.c`: `PULL_START_PX`/`PULL_MAX_PX`/`PULL_DISC_SIZE` в `SC()`,
  `icons.h` заменён на `icons_select.h`. Новых иконок в v1.3.4 нет —
  `icons_small.c` перегенерировать не пришлось.
- Языки: трёхсторонний merge-file (base v1.3.3:R3PII, theirs v1.3.4:R3PII) —
  один конфликт в `Japanese.ini` (`musicsettings_detect_changes_note`, взят
  апстрим). Ключей missing 0, duplicates 0, extra 31 — наши V3-строки;
  `scripts/check_languages.py` OK.
- Апстрим переименовал `check_languages.py` в `tools/check-languages.py`;
  git счёл это rename и нашего `scripts/check_languages.py`; наш workflow
  (`language-check.yml`) оставлен наш, файл `scripts/check_languages.py`
  восстановлен, оба лежат (содержимое одинаковое).
- `README.md`, `.github/workflows/language-check.yml`,
  `sonix-packer/sonix_firmware_packer.sh` — `--ours` (у апстрима своя версия
  packer'а с `RELEASE_BUILD`/dev-суффиксом; хунк в нём разрешён нашим текстом).
- `exports.list` перегенерирован внутри docker: + `library_check_now`,
  `pulldown_active/attach/set_enabled`, `settingsrow_toggle_expandable/expanded`;
  − `settingsrow_toggle_slider_expanded` (удалён апстримом; аддоны, если звали
  его, получат undefined на dlopen — проверить при обновлении аддонов).
- `OS_version` в `system-info.json` = `1.3.4`; `docs/V3-ANALOG.md` — Upstream
  base v1.3.4.

### Books убран из прошивки, SD card порт из Ribbon-UI (2026-12-26)

**Books.** Плитки «books» в More больше нет; э-бук-подсистема удалена из дерева
целиком (`src/gui/ebook/`, `src/system/ebook/`), `ebookpage_init`/`ebookreader_init`/
`ebooksettings_init`/`ebookmarkspage_init` убраны из `gui.c`, `config_ebook_store()`
и `ebook_config.ini` — из `config.c/h`, `main.c` и `factoryreset.c`. Ключи
`ebook*` в языках и иконки `icon_ebook_*`/`icon_menu_books` остались (безвредны;
`audiobookextras.c` пользуется `ebookmarks_*`/`ebookreader_bookmark_saved`).
`filespage.c` по-прежнему рисует значок для `.epub`.

**SD card (порт из Drane22/Ribbon-UI, GPLv3):**
- `system/device/fatcheck.c/.h`, `cardtest.c/.h` — взяты из Ribbon-UI как есть
  (свой чекер lost-кластеров FAT32/exFAT; тест 16 МБ). Хост-тест Ribbon
  `tests/fatcheck_tests.c` прогнан вручную: gcc + fatcheck.c, хост с dosfstools
  и exfatprogs, PASS (`FAT32 and exFAT lost-cluster check, guard and repair passed`).
- `system.c/.h`: `storage_probe_unclean()` (dirty-флаг boot-сектора
  FAT16/FAT32/exFAT), `storage_card_unclean/fstype/usable`,
  `storage_check_supported/card` (unmount → count_tree → fatcheck_run → mount),
  `storage_format_supported/card` (`/bin/mkfs.fat -F 32 -n SONIX`, пути fallback
  `/bin/mkfs.vfat`, `/sbin/mkdosfs`), `storage_format_active`. Handover из Ribbon
  не взят. Важно: `storage_probe_unclean(device)` вызывается и в ветке
  «карта уже смонтирована» (`mount_sd`), иначе на V3 `card_fs` остаётся OTHER и
  Check/format/состояние не работают — карта там почти всегда смонтирована до
  старта плеера.
- `gui/settings/cardpage.c/.h`: Used/Free/File system/State + unclean note, Check
  card (read → confirm → repair), Speed test, Format card (2 подтверждения,
  battery >=30% или зарядка — `battery_ok()` локально в cardpage, аналог
  `systempage`). Экран `cardpage_screen` создаётся в `gui.c` (иначе
  `lv_screen_load: Check failed`). Строка Settings → System — ключ
  `system_sd_card` (не `settings_storage`: на экране должно быть «SD card»).
- Языки BLAZE: 38 ключей `cardpage_*` взяты из Ribbon-UI (у них все 14 языков
  переведены) и дописаны в конец .ini.
- `exports.list` перегенерирован: + cardtest_run, fatcheck_run, storage_card_*,
  storage_check_*, storage_format_*; − config_ebook_store,
  config_store_move_section.
- Добавлен host `make host`: на хосте storage layer смотрит на `/mnt/sd_0`, а не
  на `SONIX_SD_ROOT` (он только для браузера), поэтому страница SD card в
  симуляторе показывает «No card»; на устройстве — реальная карта.
- **На устройстве не проверено**: dirty-флаг на 3.10 ядре, mkfs.fat из плеера,
  fatcheck на живой карте, скролл длинной страницы Storage (там больше строк).

### Прокси-коннектор для аддонов (в рамках API 2, 2026-12-27)

В плеер добавлен общий (не WG-специфичный) SOCKS5-хук для HTTP-слоя:
`http_proxy_set("socks5://host:port")` / `http_proxy_clear()` / `http_proxy_active()`
(`src/system/net/http.c`, `socks5.c/h`). Он действует в единственной точке
исходящих TCP плеера — `connect_to()` в `http.c`: при активном прокси и не
локальном хосте (loopback/`.local` идут напрямую) соединение идёт SOCKS5
CONNECT, имя передаётся как ATYP 3 (резолвит прокси, важно для регионов), TLS/SNI
и редиректы не меняются. Отказ прокси — ошибка `http_proxy_failed`, без падения
напрямую (fail closed). Настройка runtime-only: аддон ставит при старте туннеля,
`stop()` вызывает `http_proxy_clear()`. `SONIX_ADDON_API` остаётся 2 —
структуры не менялись, экспорты аддитивны. Host-тест: `tools/socks5_test.c`
(gcc + socks5.c, PASS).

### Ключик прокси в статус-баре (2026-12-27)

`topbar.c`: иконка `icon_vpn_status` (key-round SVG `assets/icons/vpn-status.svg`,
26 px → 17 px в small-наборе) в левой группе сразу после `play_icon`, перед
library/sonixlink; видна при `http_proxy_active()`, опрашивается в
`topbar_refresh_radios()` (радио-таймер 2 с, функция уже экспортирована — аддон
может дёрнуть её сразу после `http_proxy_set/clear`). Иконка добавлена в
`tools/svg_to_lvgl.py` и перегенерирована только `--small-only` (её политика:
`icons.c` не трогаем); в tinted_icons входит. Проверено в симуляторе через
LD_PRELOAD-хук, вызывающий `http_proxy_set`.

### Service registry: yandex/zvuk отрезаны при 10 declared (2026-12-27)

`SERVICE_MAX` был 8 и обслуживал и `declared[]`, и `open_services[]`; actual
services уже 8 (piped,qobuz,soundcloud,spotify,subsonic,tidal,yandex,zvuk),
плюс addonstore/gearboy с owns_paths/cache_path -> declared переполнялся на
yandex/zvuk. Фикс: `SERVICE_MAX 16` (open), `DECLARED_MAX 32` отдельно
(service.c), и `slot_read` регистрирует declared также при одном `cache_path`
(без `owns_paths` — чтобы app-аддоны не считались service tracks). Манифесты
addonstore/gearboy могут оставить owns_paths, но чище убрать owns_paths и
оставить cache_path.

### Docker-сборка в git worktree и версия (2026-12-27)

В worktree `.git` — файл, указывающий за пределы каталога репозитория. Раньше
`docker/build.sh` монтировал только рабочее дерево, `git` в контейнере отвечал
`not a git repository`, Makefile брал `BUILD_VERSION := <base>/unknown`, и
`make_bundle.py` с версией из `make print-version` отказывал
`does not carry the version ...`. Теперь `build.sh` монтирует git common dir,
если он вне дерева (`git rev-parse --git-common-dir`), и версии совпадают.

### API аддонов: 2 основной, 1 принимается с предупреждением (2026-12-27)

`SONIX_ADDON_API` = 2, но `addon.c` принимает манифест с `api: 1` и вызывает
entry/stop/service с тем номером, что в манифесте. Warning
`addon_api_old_warning` показывается тостом при каждом открытии API 1 аддона
(ключ добавлен во все 42 языковых файла трёх деревьев). API 1 и 2 различаются
только числом: структуры `addon.h`/`addon_service.h` не менялись; аддонам,
которые звали удалённые экспорты (`settingsrow_toggle_slider_expanded`,
`config_ebook_store`, `config_store_move_section`), всё равно нужна пересборка.

### Безопасное извлечение карты (2026-12-28)

`storage_eject_card()` (`system.c`) — тот же teardown, что у power-off: остановить
playback, закрыть БД/аддоны/логи, `sync()`, `umount()` (при EBUSY — remount
read-only). `card_ejected` держит supervisor и add/insert-события от remount,
сбрасывается на remove/add uevent. На странице Settings → System → SD card —
строка «Safely remove card» с подтверждением, работой в отдельном потоке и
состоянием «Safe to remove»; ключи `cardpage_eject*` и `cardpage_state_ejected`
добавлены в 14 языков BLAZE. `exports.list` пополнен `storage_card_ejected`,
`storage_eject_card`, `storage_eject_supported`. Следующий релиз после 0.7.0 —
**0.8.0** (не 0.7.x); тег `0.8.0` ставится после коммита merge.

### OTA на чистом образе 0.7.0: запятая в system-info (2026-12-28)

Проверено на устройстве: образ `1.3.3/0.7.0` (build `111220260123`) + пакет
`1.3.4/0.7.0-dirty`. Applier вставлял `"assets_version"` перед `}` без запятой,
если поля ещё не было — `system-info.json` становился невалидным JSON (образ
0.7.0 его не содержал, поэтому баг вскрылся только на чистом образе; прошлые
применения шли по ветке замены значения). Исправлено в `identity_write()`
(`bundle.c`): trim перед `}`, запятая при необходимости. Повторный тест после
фикса: JSON валиден, 56 файлов совпадают по sha/размеру/режиму, бинарник
заменён, staging очищен. Снимок: `/tmp/opencode/device-snapshots/after-ota-fixed/`.
