---
name: sonix-update
description: Use when changing, building, testing or debugging the Sonix player's update paths on the TempoTec V3 Analog - making a release package or component bundle, touching require/version gates, the update-paths list, the launcher's swap, the applier's staging/trial/rollback, index.json and the site payload, or when a device "says no update", refuses a package ("needs firmware image", "not a player package", "older", "is what is running"), loses its player after an update, or comes back with a stale language/font/asset set. Trigger words - ota, обновление по воздуху, пакет обновления, бандл, bundle, manifest.json, index.json, requires_image, requires_port, assets_version, update-paths.list, sonix_launch, player.new, player.prev, update.lock, pending, trial, откат, rollback, checksum, v3_analog.upt payload.
---

# Updates: what travels, how it lands, how it is undone

Read this before touching anything in the update chain. The rules below were
paid for on the device; the reasoning lives in `docs/PLAYER-UPDATE.md`,
`docs/BUILD.md` and `.opencode/NOTES.md`.

## State of the world (2026-12-10)

Implemented:

- **v1 package** (`kind: "player"`, `format: 1`): a plain tar with
  `manifest.json` + `sonix_player`. Built by
  `sonix-player/tools/make_update_package.sh`, which `make -s -C sonix-player
  package` calls; CI (`.github/workflows/player-package.yml`) builds it per board
  and publishes it with `index.json`.
- **The launcher's swap** (`sonix-player/launcher/sonix_launch.c`, freestanding,
  no libc): lock → backup on card → `unlink` + copy + `fsync` + `chmod` → `exec`.
- **The commit**: the player deletes `/data/update.lock` and the card's staging
  files in `playerupdate_mark_healthy()` (`main.c`, right before the event loop).
  A player that never gets there is undone by the launcher on the next boot.
- **`sonix-packer/tools/update-paths.list`** + `update_paths.py` — every path this
  port has ever shipped; append-only, checked in CI.

- **The set travels inside the package** (2026-12-11). A release publishes **one**
  file: `sonix-player-update-<board>.tar` = the package manifest, the binary,
  `bundle.json`, and every file this port owns. `tools/embed_bundle.py` folds it
  in; the applier (`bundle.c`) reads the folded layout on its first start, verifies
  every file, replaces, removes `known - files`, writes `assets_version`, and
  commits after the interface is up. Verified from a real 0.6.0 in one update.
  **There is no second artifact and no `components` field in the index** — do not
  add one.

Still **not implemented** (do not assume the code exists): the "you need a newer
image" gate (`requires_port`/`requires_assets`, `port_version` in
`system-info.json`, CI setting `requires_image`).

## What may and may not travel

Never over OTA, under any circumstances: `usr/bin/sonix_launch`,
`usr/bin/sonix_player.sh`, `etc/init.d/**`, the kernel, U-Boot, the rootfs, the
recovery. They run before anything could roll back, so a bad one is a device that
only recovery fixes. This is why they are absent from `update-paths.list` — the
list is what a bundle is allowed to name, so leaving them out is the enforcement,
not a comment.

Everything else that is ours is fair game: `usr/resource/sonix/**` (fonts,
languages, icons, images, components), our libs (`libbluetooth.so.3`,
`libfdk-aac.so.2`, `libldacBT_*.so.2`, `libopenaptx.so.0`,
`libasound_module_pcm_bluealsa.so`), `bluetoothd`, `bluealsa`, `bt_init`,
`main.conf`, the D-Bus policy, `alsa.conf.d/20-bluealsa.conf`.

`usr/resource/sonix/components/system-info.json` is also absent from the list: the
applier rewrites its `port_version`/`assets_version` fields in place. A bundle
must never ship its own copy — it would fight the identity of the image.

## The deletion rule (why there are no leftovers)

A bundle's manifest has two lists:

- `files` — what should exist after the update: path, mode, size, sha256;
- `known` — every path ever shipped, i.e. a copy of `update-paths.list`.

```
write  = files
delete = known − files   (only what is actually on the disk)
```

An old bundle applied to a new device gives exactly the old set; a new bundle on
any old device leaves no file of the old set behind. Nothing is version-specific,
nothing is a delta, and there is no per-release list to maintain.

`files ⊆ known` is required: a path in `files` that is not in `known` is a bundle
that forgot to append to the list, and it is refused rather than half-applied.

## Adding a path (the only routine chore)

```sh
# 1. ship the file in the asset tree or the build, then register it:
python3 sonix-packer/tools/update_paths.py add usr/resource/sonix/language/Norsk2.ini
# 2. the list is sorted and validated for you; CI refuses a removed path
python3 sonix-packer/tools/update_paths.py check --against "$(git describe --tags --abbrev=0)"
```

Refusals are deliberate and carry their reason: `etc/init.d/**`,
`usr/bin/sonix_launch`, `usr/bin/sonix_player.sh`, `usr/bin/sonix_player`,
`usr/resource/sonix/components/system-info.json`.

`update_paths.py diff --tree <extracted rootfs>` compares a real tree with the
list: `untracked` lines are files we ship but never registered (they could never
be cleaned up), `absent` lines are paths we no longer ship (normal after a
removal).

## Building a component bundle

```sh
# the set, then the package with it folded in -- one artifact for the release
python3 sonix-player/tools/make_bundle.py sonix-player/sonix_player \
        v3_analog 1.3.3/0.7.9 /tmp/bundle.tar
BUNDLE=/tmp/bundle.tar sonix-player/tools/make_update_package.sh \
        sonix-player/sonix_player 1.3.3/0.7.9 v3_analog /tmp/out
python3 sonix-player/tools/make_bundle.py --check /tmp/out/sonix-player-update-v3_analog.tar

adb push /tmp/bundle.tar /mnt/sd_0/bundle.tar
/usr/bin/sonix_player --install-package /mnt/sd_0/bundle.tar   # stages binary + bundle
adb shell 'sync; reboot'                                       # launcher swaps, player applies
adb shell 'cat /data/bundle.log'                               # "applied 56 files, version …, assets …"
```

The manifest must name a version *newer* than the running player, or the install is
refused as `same`. Two hops are needed on a device whose player predates the
bundle support: first a v1 package (the binary), reboot, then the bundle.

The archive is: `manifest.json`, `sonix_player`, then `files` in the manifest's own
order. `files` must be a subset of `known`, and `known` is
`sonix-packer/tools/update-paths.list` typed out in full — that is what makes the
deletion set computable. A bundle that omits a path listed in `known` deletes it
from the device: verified on 2026-12-10 with `usr/bin/shairport_on.sh`.

## Building and shipping a package

```sh
make -s -C sonix-player print-version BOARD=tempotec_v3   # 1.3.3/0.6.0 -- vendor base/ours
make -s -C sonix-player print-board   BOARD=tempotec_v3   # v3_analog
make -s -C sonix-player package       BOARD=tempotec_v3   # build_pkg/sonix-player-update-v3_analog.tar
sonix-packer/tools/make_payload.sh <out.tar.gz> <version> <stamp>   # the image payload
```

Three names, and they are not interchangeable: `BOARD=tempotec_v3` is the make
knob, `BOARD_ASSET=V3ANALOG` is the packer's asset directory, `BOARD_ID=v3_analog`
is what the manifest says. Passing `BOARD=v3_analog` is the classic mistake: it
falls into the "unknown board" branch, and the version comes out `unknown/…`.

The package is a plain tar on purpose: the player has ~1 MB of free RAM and
cannot inflate a 32 KB-dictionary stream in the one program that must not run out
of memory. A `.tar.gz` package is a regression, not an optimisation.

The version string is `<vendor base>/<ours>`. `1.3.3` is the *vendor's* version
and is not ours; our release versions (`0.6.0`) live after the slash, and only
that part is compared by `version_decide()`.

## Testing on the device

```sh
adb push <package>.tar /mnt/sd_0/sonix-player-update.tar
/usr/bin/sonix_player --install-package /mnt/sd_0/sonix-player-update.tar
/usr/bin/sonix_player --verify /mnt/sd_0/sonix/sonix_player <sha256>
/usr/bin/sonix_player --update-from-index        # the whole network path
```

Staging writes `<card>/sonix/player.new`, `player.sha256`, `pending` and keeps
`update.tar`. The reboot is the caller's. After the reboot:

```sh
cat /data/sonix-launch.log                       # every decision the launcher made
ls -l /usr/bin/sonix_player /mnt/sd_0/sonix/     # the swap and the cleanup
cat /usr/resource/sonix/components/system-info.json   # build_version, port_version
```

`adb reboot` does not work on this adbd: use `adb shell 'sync; reboot'`.

## When it refuses or fails

| symptom | where it comes from | what to do |
|---|---|---|
| `not a player package (kind '…')` | old player, newer `kind` | ship a v1 package first; kinds do not cross |
| `older` / `is what is running` | `version_decide()` against `player_version()` | the version string is the binary's, not the file's |
| `needs firmware image …` | `requires_image`/`requires_port` | the gate: an image is genuinely required, say so in the notes |
| `pending` with no `player.new` | a refused or interrupted staging | the launcher drops it and starts the player; no action |
| lock survives a boot, log says `rolled back` | the new binary never reached `mark_healthy()` | expected recovery; read the player's own log for why |
| lock survives and the log says `a lock from another rootfs` | image flashed mid-update | correct: nothing is restored over a fresh image |
| player is gone, nothing running | launcher killed by hand | `setsid /usr/bin/sonix_player.sh </dev/null >/dev/null 2>&1 &` — but a reboot is better |
| `/data/bundle.log` says `applied 0 files` or `failed: ` | a defect in the applier, not in the package | read the line; it reports the counter from the manifest it parsed |
| a bundle installed, nothing changed, staging gone | the apply never found the card (`storage_sd_root()` is empty that early) or the archive (`--install-package` does not copy to `sonix/update.tar`) | `bundle.path` and `card_base()` exist for exactly these two |

## Invariants that must survive any change

- The launcher is freestanding and knows exactly one file. Any component logic in
  it is a regression: it has no libc, no display and no notion of "the player
  works", so it can only guess.
- The commit belongs to the process that knows the interface came up — the player.
- `/data` is the only place that survives a flash; anything written there must be
  invalidated by comparing the image's own `build_version`.
- A new interface string has to be added to all 14 language files of all three
  asset trees (`assets/BLAZE`, `assets/R1`, `assets/R3PII`) by hand, or the screen
  shows the bare tag. `scripts/check_languages.py` exists and checks exactly that
  (keys, duplicates, `%s` placeholders, and every `tr("…")` in the source) but it
  is **not** in CI and today reports ~69 pre-existing holes in R1/R3PII, so run it
  before and after your edit and read the delta, not the exit code.
- The packer's image and the browser's image are two implementations of the same
  tree (`sonix-packer/tools/install_tree.sh`, `web/lib/install.js`); a change to one
  without the other is a divergence, and `sonix-packer/tools/webtest/run.mjs build`
  is what proves they still agree.
- The browser builder validates nothing of ours, on purpose: a payload that is
  wrong makes it build a wrong image, and the failure belongs to CI, which checks
  the artefact (`fix_panel_note.sh` runs in `make_payload.sh`, and the workflow
  fails if `480x720` survives into the language files). Do not add checks to
  `web/lib/install.js`.
