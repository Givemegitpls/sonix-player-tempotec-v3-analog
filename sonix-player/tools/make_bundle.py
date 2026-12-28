#!/usr/bin/env python3
"""Builds a components bundle: the player and every file it ships, in one tar.

    make_bundle.py <sonix_player> <board-id> <version> <out.tar> [--assets-version X]
    make_bundle.py --check <out.tar>

The bundle is what the player applies by itself after the launcher has swapped
the binary (see sonix-player/src/system/device/bundle.h). Its manifest names two
lists:

  files   every path this bundle ships, with mode, size and sha256 -- the set the
          device must end up with
  known   every path this port has ever shipped, from
          sonix-packer/tools/update-paths.list

and the applier deletes `known - files` that it finds on the device. That is how
a device updated from any older version ends up with exactly this set and no
leftovers, without a per-release list of removals anywhere.

The archive layout is the manifest first, then sonix_player, then `files` in the
order the manifest lists them: the player's tar reader walks one stream, so the
order is part of the format, not a convenience.

Nothing forbidden travels. The launcher and the boot path are refused by the
player at apply time; they are refused here too, so a mistake is a build failure
and not a device that will not start.

The version is the binary's own: the player refuses a package whose version is not
newer than the one it runs, and the bundle reports the version it applied, so the
two disagreeing is a release mistake -- checked here, not discovered on a device.

The asset version names the set, not the build: <date of the commit>.<8 hex of the
paths and their digests>. It is derived, not remembered, so two builds of one tree
agree and a set that changed never keeps the old name.

`--check` re-reads an archive and verifies the contract (order, subsets, digests,
forbidden paths) without writing anything: what CI runs on the artefact.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import subprocess
import sys
import tarfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LIST = ROOT / "sonix-packer" / "tools" / "update-paths.list"
ASSETS = ["sonix-packer/assets/BLAZE", "sonix-packer/assets/V3ANALOG"]

FORBIDDEN_EXACT = {
    "usr/bin/sonix_player",
    "usr/bin/sonix_launch",
    "usr/bin/sonix_player.sh",
    "usr/resource/sonix/components/system-info.json",
}


def die(message: str) -> None:
    print(f"make_bundle: {message}", file=sys.stderr)
    raise SystemExit(1)


def read_paths() -> list[str]:
    if not LIST.exists():
        die(f"{LIST} is missing")
    out = []
    for line in LIST.read_text(encoding="utf-8").splitlines():
        text = line.strip()
        if text and not text.startswith("#"):
            out.append(text)
    return sorted(out)


def forbidden(path: str) -> str | None:
    if path in FORBIDDEN_EXACT:
        return "the launcher or the boot path owns it; only an image changes it"
    if path.startswith("etc/init.d/"):
        return "init scripts run before anything can roll back"
    return None


def sources(paths: list[str]) -> dict[str, Path]:
    """Where each shipped path comes from: the later asset tree wins, as in the image."""
    found: dict[str, Path] = {}
    for asset in ASSETS:
        base = ROOT / asset
        if not base.is_dir():
            die(f"no asset tree at {asset}")
        for path in paths:
            candidate = base / path
            if candidate.is_file() or candidate.is_symlink():
                found[path] = candidate
    return found


def language_fix(copies: dict[str, Path]) -> None:
    """The screensaver note names a panel; the Blaze's assets say 480x720."""
    fixed = {p for p in copies if p.startswith("usr/resource/sonix/language/") and p.endswith(".ini")}
    if not fixed:
        return
    work = Path("/tmp/sonix-bundle-language")
    if work.exists():
        subprocess.run(["rm", "-rf", str(work)], check=True)
    work.mkdir(parents=True)
    for path in fixed:
        (work / Path(path).name).write_bytes(copies[path].read_bytes())
    subprocess.run(
        ["sh", str(ROOT / "sonix-packer/tools/fix_panel_note.sh"), str(work)],
        check=True,
        stdout=subprocess.DEVNULL,
    )
    for path in fixed:
        copies[path] = work / Path(path).name



def git_date() -> str:
    try:
        out = subprocess.run(
            ["git", "-C", str(ROOT), "log", "-1", "--format=%cd", "--date=format:%Y.%m.%d"],
            check=True,
            capture_output=True,
            text=True,
        ).stdout.strip()
    except (subprocess.CalledProcessError, FileNotFoundError):
        out = time.strftime("%Y.%m.%d")
    return out or time.strftime("%Y.%m.%d")


def derive_assets_version(entries: list[dict]) -> str:
    digest = hashlib.sha256()
    for entry in entries:
        digest.update(f"{entry['path']} {entry['sha256']}\n".encode())
    return f"{git_date()}.{digest.hexdigest()[:8]}"


def check_archive(path: Path) -> int:
    """The contract, re-read from the bytes that would ship.

    Two archive shapes are accepted, because the release ships one of them and the
    bundle is its first half:

      manifest.json (components), sonix_player, files   a bundle
      manifest.json (player), sonix_player, bundle.json, files
                                                        a package with the bundle
                                                        folded in -- one artifact,
                                                        which is what a release
                                                        carries
    """
    problems = []
    with tarfile.open(path, "r") as tar:
        names = tar.getnames()
        if names[:2] != ["manifest.json", "sonix_player"]:
            problems.append(f"the archive starts with {names[:2]}, not manifest.json and sonix_player")
        first = json.load(tar.extractfile("manifest.json"))
        folded = first.get("kind") == "player"
        member_of = (lambda name: "res/" + name) if folded else (lambda name: name)
        if folded:
            if names[2] != "bundle.json":
                problems.append(f"the package's third member is {names[2]}, not bundle.json")
                return 1
            manifest = json.load(tar.extractfile("bundle.json"))
            names = [names[0], names[1]] + [n[4:] for n in names[3:]]  # res/ and bundle.json
        else:
            manifest = first
        if manifest.get("kind") != "components" or manifest.get("format") != 2:
            problems.append(f"kind/format is {manifest.get('kind')}/{manifest.get('format')}")
        files = manifest.get("files", [])
        known = set(manifest.get("known", []))
        ordered = [f["path"] for f in files]
        if names[2:] != ordered:
            problems.append("the members after sonix_player are not in the manifest's order")
        if len(set(ordered)) != len(ordered):
            problems.append("the manifest lists a path twice")
        for entry in files:
            if entry["path"] not in known:
                problems.append(f"{entry['path']} is in files but not in known")
            reason = forbidden(entry["path"])
            if reason:
                problems.append(f"{entry['path']}: {reason}")
            member = tar.getmember(member_of(entry["path"]))
            mode = member.mode & 0o777
            if mode != entry["mode"]:
                problems.append(
                    f"{entry['path']} has mode {mode:o}, the manifest says {entry['mode']:o}"
                )
            data = tar.extractfile(member).read()
            if len(data) != entry["size"]:
                problems.append(f"{entry['path']} is {len(data)} bytes, the manifest says {entry['size']}")
            if sha256(data) != entry["sha256"]:
                problems.append(f"{entry['path']} does not match its digest")
        player = tar.extractfile("sonix_player").read()
        if sha256(player) != manifest["player"]["sha256"]:
            problems.append("sonix_player does not match the manifest")
        version = manifest.get("version", "")
        if version and version.encode() not in player:
            problems.append(f"the binary does not carry the version {version}")
        if not manifest.get("assets_version"):
            problems.append("no assets_version")
    if problems:
        print("make_bundle: PROBLEMS:", file=sys.stderr)
        for problem in problems:
            print(f"  - {problem}", file=sys.stderr)
        return 1
    print(f"make_bundle: {path} is valid: {len(files)} files, version {version}, assets {manifest['assets_version']}")
    return 0


def check_trees(paths: list[str]) -> None:
    """Every file we ship in the asset trees has to be in update-paths.list.

    The image copies those trees wholesale; the bundle ships only what the list
    names. A file added to the trees and forgotten in the list would be in a
    freshly flashed image and missing from a device updated over the air -- a
    difference nothing else would report.
    """
    missing = []
    for asset in ASSETS:
        base = ROOT / asset
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if not path.is_file() and not path.is_symlink():
                continue
            rel = str(path.relative_to(base))
            if forbidden(rel) is not None:
                continue
            if rel not in paths:
                missing.append(f"{asset}/{rel}")
    if missing:
        die("in the asset trees but not in update-paths.list (add with update_paths.py add):\n  "
            + "\n  ".join(missing))


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def tar_add(tar: tarfile.TarFile, name: str, data: bytes, mode: int, executable: bool = False) -> None:
    info = tarfile.TarInfo(name)
    info.size = len(data)
    info.mode = mode
    info.mtime = 0
    info.uid = info.gid = 0
    info.uname = info.gname = ""
    info.type = tarfile.REGTYPE
    if executable:
        info.mode |= 0o111
    tar.addfile(info, io.BytesIO(data))


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", metavar="TAR", help="verify an archive instead of building one")
    parser.add_argument("player", nargs="?", help="the player binary to ship")
    parser.add_argument("board", nargs="?", help="board id, board.h's update stem")
    parser.add_argument("version", nargs="?", help="the binary's own version (<base>/<tag>)")
    parser.add_argument("out", nargs="?", help="where to write the archive")
    parser.add_argument(
        "--assets-version",
        help="name the set by hand; by default it is derived from the commit date and the contents",
    )
    args = parser.parse_args(argv[1:])

    if args.check:
        return check_archive(Path(args.check))
    if not (args.player and args.board and args.version and args.out):
        parser.print_usage(sys.stderr)
        return 2

    player_path = Path(args.player)
    board, version = args.board, args.version
    out = Path(args.out)
    if not player_path.is_file():
        die(f"no player at {player_path}")

    known = read_paths()
    for path in known:
        reason = forbidden(path)
        if reason:
            die(f"{path} is in update-paths.list: {reason}")

    check_trees(known)

    copies = sources(known)
    missing = [p for p in known if p not in copies]
    if missing:
        die("in the list but in no asset tree: " + ", ".join(missing))
    language_fix(copies)

    player = player_path.read_bytes()
    if version.encode() not in player:
        die(f"{player_path} does not carry the version {version}: build it with that version, or name the "
            f"bundle after the binary")
    files = []
    blobs = {}
    for path in known:  # sorted, the same order in the manifest and the archive
        data = copies[path].read_bytes()
        blobs[path] = data
        files.append(
            {
                "path": path,
                "size": len(data),
                "mode": 0o755 if os.access(copies[path], os.X_OK) else 0o644,
                "sha256": sha256(data),
            }
        )

    assets_version = args.assets_version or derive_assets_version(files)
    manifest = {
        "kind": "components",
        "format": 2,
        "board": board,
        "version": version,
        "assets_version": assets_version,
        "player": {"name": "sonix_player", "size": len(player), "sha256": sha256(player)},
        "files": files,
        "known": known,
    }
    import json

    manifest_bytes = (json.dumps(manifest, ensure_ascii=False, indent=2) + "\n").encode()

    out.parent.mkdir(parents=True, exist_ok=True)
    with tarfile.open(out, "w", format=tarfile.USTAR_FORMAT) as tar:
        tar_add(tar, "manifest.json", manifest_bytes, 0o644)
        tar_add(tar, "sonix_player", player, 0o755, executable=True)
        for entry in files:
            path = entry["path"]
            tar_add(tar, path, blobs[path], entry["mode"])

    total = sum(f["size"] for f in files) + len(player)
    print(
        f"make_bundle: {out} ({out.stat().st_size} bytes), {len(files)} files, "
        f"{total} bytes unpacked, version {version}, assets {assets_version}"
    )
    return check_archive(out)


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
