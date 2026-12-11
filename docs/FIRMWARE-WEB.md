# The firmware page

A static page that turns the vendor's `v3_analog.upt` into this port's firmware
image **in the user's browser**. Nothing is uploaded; the page has no server side
at all.

It exists because of the licence, not for convenience: the built image is a
modified copy of the vendor's firmware — HiBy's binaries, Ingenic's kernel, the
vendor bootloader — and the vendor's licence does not allow publishing it
(`BUILD.md`, "Distributing an image"). Handing out a page that builds it on the
user's machine, out of the user's own copy, is the one way to ship the feature
without shipping the image.

```
web/index.html          the drop zone, the steps, the download link
web/app.js              UI, and the worker's message plumbing
web/worker.js           the build, off the main thread
web/lib/iso9660.js      reads the six files of the .upt, writes the new ISO
web/lib/ubifs.js        reads the rootfs out of SYSTEM.UBI
web/lib/vfs.js          the tree in memory, contents unpacked on demand
web/lib/install.js      install_tree.sh + trim_stock.py + fix_update_md5.py
web/lib/mkfs-ubifs.js   mounts the tree into wasm, calls mkfs.ubifs, reads it back
web/lib/payload.js      the port's own files, from a payload archive
web/lib/versions.js     the versions the selector offers (versions.json)
web/lib/tar.js          the tar layer (gzip is the browser's DecompressionStream)
web/lib/md5.js          UPDATE.TXT's digests; WebCrypto has no MD5
```

## Is this the right image?

Never a question for the user: the page reads the answer out of the file and
refuses with a sentence naming what it found (`web/lib/guard.js`, tested by
`sonix-packer/tools/webtest/guard.test.mjs`, both run before a deploy).

| what | evidence | why it is the one to check |
|---|---|---|
| the model | `VERSION.TXT` says `name=v3_analog` | the vendor's own name for the board, and free to read |
| the vendor base | `UBOOT.BIN` md5 `1f54858d…` (1.3) or `e1b0c012…` (1.0) | a wrong bootloader is the only mistake this device cannot undo, and its digest is what tells the two bases apart |
| the same base, again | `UIMAGE.BIN` md5 `35889275…` (1.3) or `49d032f8…` (1.0) | one digest can in principle belong to more than one board, and the kernel has to be the *same* base's: two halves of one image, never a mix |
| the base inside the rootfs | `usr/resource/config.json` says `"version":"1.3"`; the vendor's 1.0 has no such file | the `.upt` never states the vendor version, the rootfs does — and on 1.0 its absence is the evidence |

Two bases are accepted, and the page says in the log which one it found:
**1.3, recommended** — the base everything was measured against — and **1.0**, the
older one, still offered because the vendor only ever published that one, whose
kernel predates the battery and charging rework. Anything else is refused with a
sentence naming both bases and their digests. The version in `system-info.json`
(`OS_version`) is *Sonix's* version, not the vendor base, and does not change with
it. Where to get either: the vendor publishes its firmware on
<https://www.tempotec.net/pages/firmware-download> (today that page lists the V3's
1.0; the 1.3 build comes from TempoTec support).

## What it does, step by step

1. Reads the `.upt` as ISO9660 and refuses anything whose `UBOOT.BIN` is not one
   of the two V3 Analog stock bootloaders — `1f54858d6b4e6f482a81a3378c0e5bf8`
   (vendor 1.3) or `e1b0c012da7094b8a9686f15c9132ce1` (vendor 1.0) — and then
   checks that the kernel belongs to the same base. That pair is the check that
   matters: a wrong bootloader is the only mistake this device cannot undo.
2. Unpacks the rootfs from `SYSTEM.UBI`. It is a **bare UBIFS image**, not a UBI
   container — no EC/VID headers — so the reader is a linear pass over the LEBs,
   keeping the highest `sqnum` per inode, per (inode, block) and per
   (parent, name). LZO data nodes are decompressed by the same wasm module that
   wrote them.
3. Installs the player, the launcher and the asset trees, rewrites the init
   script, sets `system-info.json`'s `OS_version` and `build_version`, drops the
   stock interface resources — `install_tree.sh`, ported.
4. Drops the stock player's decoders and the duplicated `libcrypto` — 7.45 MB —
   and proves nothing left refers to them (no remaining file names a removed
   soname, no dangling symlink under `lib/` or `usr/lib/`) — `trim_stock.py`,
   ported.
5. Packs the tree with `mkfs.ubifs` (**the real mtd-utils, compiled to wasm32**),
   same geometry as the packer: `-x lzo -e 0x1F000 -c 480 -m 0x800`.
6. Recomputes the MD5s in `UPDATE.TXT` (`fix_update_md5.py`) and writes the ISO.

The kernel, the bootloader, `VERSION.TXT` and `_GITIGNO` are carried through
byte for byte.

## Versions

The page is **pinned to a tag**. It offers that tag's payload and nothing else: not
the tip of a branch, not the newest commit, and not even "the newest tag" — a build
that was never released cannot be flashed with any confidence, so a page that
followed the branch would be offering one.

`_site/versions.json` is generated at deploy time by
`sonix-packer/tools/make_versions_json.sh <site> <owner/repo> <tag>`, which:

1. asks the GitHub API for that tag's release and requires a
   `firmware-payload-<board>.tar.gz` asset in it (attached by
   `.github/workflows/player-package.yml` when the tag was pushed); no such release,
   no such asset — the deploy fails rather than publishing a page with nothing to
   build;
2. takes that payload apart into the two halves the browser can fetch.

The label is the image's version, `<vendor firmware>/<port version>` —
`1.3.0/0.5.2` — because the tag alone would hide which vendor image the payload was
built on. `0.5.2` is the port's own tag; `1.3.0` is the vendor base marker and
carries no release.

The deploy does **not** build the player. It no longer needs the MIPS toolchain:
the payload comes from the release asset, and only the wasm `mkfs.ubifs` is built
from the tag's tree (and cached). A deploy is a couple of minutes rather than the
hour a player build costs.

Redeploying is deliberate, not automatic: the page changes when a tag is released
(the release job dispatches the run) or when someone runs the workflow by hand with
a tag. A push to `main` does not touch it.

A release is where a complete payload lives; the site does not keep a copy of it.
It cannot keep one either: a browser cannot fetch a GitHub release asset — the
download 302s to a signed object URL (`release-assets.githubusercontent.com`) that
answers without `Access-Control-Allow-Origin`, and `fetch()` from the page is
refused.

So the payload is served in two halves (`sonix-packer/tools/make_site_payload.sh`):

| served | what | size |
|---|---|---|
| `payload/<tag>.player.tar.gz` | `payload.json`, `sonix_player`, `sonix_launch` | ~2.9 MB |
| `payload/blobs/assets-<sha:12>.tar.gz` | `assets/BLAZE` + `assets/V3ANALOG` | ~22 MB, named by its content |

The blob name carries its digest, so the asset tree is stored once however many
versions use it, and the browser caches it. The whole site is ~26 MB. Every half
carries its sha256 in `versions.json`, and both are checked before anything is
unpacked (`sha256 mismatch` is a refusal, not a warning).

`stage_site.sh` writes a single `local` entry instead (`--local`), built from the
tree, because a local stage is for working on the page — that is the one place a
non-released build appears, and it never reaches the published site.

## What the page fetches, and why it is not the vendor's

The stock image has HiBy's player in it; the port's files are not derivable from
it. So the page downloads **one archive** from the same origin:

```
versions.json                        one entry: the newest released tag
payload/<tag>.player.tar.gz          payload.json, sonix_player, sonix_launch
payload/blobs/assets-<sha:12>.tar.gz  assets/BLAZE + assets/V3ANALOG
wasm/mkfs_ubifs.js                   the emscripten loader
wasm/mkfs_ubifs.wasm                 mkfs.ubifs + LZO + zlib, 152 KB
```

The complete payload (`firmware-payload-<board>.tar.gz`, ~26 MB) is what a release
publishes; the page never sees it whole.

`assets/BLAZE` and `assets/V3ANALOG` are what `v3_analog_packer.sh` installs over
the stock rootfs; both are in this repository and are published from it already.
One string in them is not carried through as it is: `make_payload.sh` runs
`tools/fix_panel_note.sh` over `assets/BLAZE`'s language files, which rewrites the
screensaver's note from the Blaze's 480x720 to this board's 320x480 — the player
judges the card's `Screensaver` folder by the panel size, so the assets' own
number would send the user to pictures it refuses. `install_tree.sh` runs the same
script over the image's tree, which is what keeps the browser build and
`v3_analog_packer.sh` from saying different things.
The archive is ~26 MB (40.8 MB unpacked) and is cached by the browser the way any
static file is. `payload.json` inside it carries the version string and the build
stamp, which become `OS_version` and `build_version` in the image — the stamp has
to move between builds or the player will not offer the image as an update.

## Where the wasm comes from

`sonix-packer/tools/wasm/build.sh` builds it, in the image
`sonix-packer/docker/wasm` describes (Ubuntu 24.04 + emscripten 3.1.6). Sources
are pinned by sha256 in `tools/wasm/inside.sh`: mtd-utils 2.2.0 (the same version
the packer's tools image carries), lzo 2.10, zlib 1.3.2.

```sh
sonix-packer/tools/wasm/build.sh          # -> sonix-packer/build-wasm/out/
```

Both workflows cache the *image* as well (`wasm-image-<hash of the Dockerfile>`):
`docker save` after the first build, `docker load` on every later run, so a deploy
does not reinstall emscripten from `archive.ubuntu.com`. It used to, and on
2026-12-01 the mirror dropped the connections mid-install and took a page deploy
with it (`Connection failed`, `Network is unreachable`, 11 minutes of apt). The
Dockerfile now also retries (`Acquire::Retries`) and stays on IPv4
(`Acquire::ForceIPv4`), because the build container has no IPv6 route.

Three things in there are not obvious, and are commented where they live: Debian's
clang renames a wasm `main` to `__main_argc_argv` (so `mkfs.ubifs` is built with
`-Dmain=mkfs_ubifs_main`), emscripten's ioctl syscall aborts on an unknown request
(so `mkfs.ubifs` is built with `-Dioctl=wasm_ioctl_stub`), and the tree is mounted
through a custom read-only filesystem rather than copied into MEMFS (69 MB of
files, and modes come out of MEMFS defaults).

## Trying it locally

```sh
sonix-player/docker/build.sh target BOARD=tempotec_v3 -j"$(nproc)"   # once, 20-60 min
cp -p sonix-player/sonix_player sonix-player/sonix_launch sonix-packer/
sonix-packer/tools/wasm/build.sh
sonix-packer/tools/stage_site.sh
cd _site && python3 -m http.server 8000      # open http://localhost:8000/
```

`stage_site.sh` stages exactly what `.github/workflows/pages.yml` deploys; it calls
`make_versions_json.sh` without a repository, so a local stage offers its own build
alone. To see the release entries locally, run that script by hand with a
repository and a `GH_TOKEN` in the environment.

Publishing is one command, for one tag:

```sh
gh workflow run pages.yml --ref main -f tag=0.5.2
```

or Actions → "Firmware page" → Run workflow, with the tag in the box. The workflow
checks the tag's tree out, builds the wasm from it, takes the payload from that
tag's release and deploys. `player-package.yml` issues the same command at the end
of a release job, so publishing a release publishes the page.

That ties every page deploy to a release, which is right for a release and wrong for
a change to the page itself — a wording fix in the guard used to wait for the next
player build. So there is a second, tagless job for exactly that:

```sh
gh workflow run pages-web.yml --ref main
```

or Actions → "Firmware page (web only)" → Run workflow, with nothing to fill in. It
takes the code from `main` (`web/`, the guard, the texts), builds the wasm from the
same tree, runs `sonix-packer/tools/webtest/guard.test.mjs` first, and takes the
*payload* from the newest release — the page keeps offering released builds, it is
only the builder that follows the branch. Manual on purpose: a page that redeploys
on every commit is a page nobody looked at.

Only `main` deploys: both jobs are gated on `github.ref == 'refs/heads/main'`, so a
dispatch from any other branch neither builds nor deploys. That is not politeness —
the `github-pages` environment refuses any other ref ("Branch ... is not allowed to
deploy to github-pages due to environment protection rules"), and a release event's
ref is the tag, which is why the run is dispatched on `main` with the tag as an
input rather than triggered by the release itself.

**Pages has to be enabled once** for the repository (Settings → Pages → Source:
GitHub Actions) — that is the owner's click, not something a workflow can do for
itself.

## Verifying a build without a device

`sonix-packer/tools/webtest/run.mjs` runs the page's own modules under Node on a
real image:

```sh
# the readers against ubi_reader's extraction of the same file (contents hashed)
node sonix-packer/tools/webtest/run.mjs read --ref /tmp/ref-stock

# the whole page: read, install, trim, pack, UPDATE.TXT -- compared with the tree
# sonix-packer/v3_analog_packer.sh built from the same binaries
SKIP_PLAYER_BUILD=1 sonix-packer/v3_analog_packer.sh              # the reference
node sonix-packer/tools/webtest/run.mjs build \
     --payload-archive /tmp/opencode/payload.tar.gz \
     --ref sonix-packer/build/verify/SYSTEM --out /tmp/ours.upt
```

Both pass on the stock 1.3 image today: 2545 entries read back byte for byte, and
a built image whose tree is identical to the packer's (916 entries, contents and
modes compared).

The reference tree is `sonix-packer/build/verify/SYSTEM`, which has ~916 entries —
that is the port's tree, not a truncated one: the stock interface's resources
(`usr/resource/litegui`, `layout`, `str`, `fonts`) are the bulk of the vendor
image's file count and `install_tree.sh` deletes them.

## What is not in the image, and what to expect

- **Podcast Index and Last.fm keys.** The packer puts a sealed
  `streaming-keys.bin` into the rootfs when it is present; it is not in the
  repository and the page does not ask for it. Those two services stay unsigned-in
  until an image is built with the keys (`BUILD.md` §7).
- **A different kernel.** `KERNEL_IMAGE=` is a packer option; the page always
  carries the stock `UIMAGE.BIN`. Nothing supported needs another kernel
  (`KERNEL.md`).
- **Addons.** They live on the card, not in the image (`ADDONS.md` in the addons
  repository).
- **Byte-identical rebuilds.** The tree is identical; the image is not byte for
  byte, for the same reason the packer's own builds are not: `mkfs.ubifs` writes a
  random filesystem UUID and files carry build-time mtimes.
- **Very old browsers.** The page needs ES modules in a worker,
  `DecompressionStream`, WebCrypto, and ~1 GB of memory while it runs (the tree
  and the image both live in the worker).
