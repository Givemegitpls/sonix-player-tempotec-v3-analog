#!/usr/bin/env python3
"""Puts a component bundle inside a player package, in place.

    embed_bundle.py <player-package.tar> <bundle.tar>

A player that predates bundles -- 0.6.0 and everything before this release --
cannot read one, and there is no index entry it would look at. What it does do is
install the binary from a package and leave the archive on the card: it verifies
the member after the manifest and ignores everything after that.

So the bundle travels there. The package becomes:

    manifest.json   the player package's own (kind player, format 1)
    sonix_player    the binary the old player installs
    bundle.json     the bundle's manifest, renamed
    ...             the bundle's files, in the bundle manifest's order

and the player this package installs finds them on its first start: same archive,
same digests, nothing to download. One update, from any version.

The archive stays a plain tar for the reason the package is one (see
make_update_package.sh): the player has about a megabyte of free RAM.
"""

from __future__ import annotations

import io
import sys
import tarfile
from pathlib import Path


def die(message: str) -> None:
    print(f"embed_bundle: {message}", file=sys.stderr)
    raise SystemExit(1)


def add(tar: tarfile.TarFile, name: str, data: bytes, mode: int) -> None:
    info = tarfile.TarInfo(name)
    info.size = len(data)
    info.mode = mode
    info.mtime = 0
    info.uid = info.gid = 0
    info.uname = info.gname = ""
    tar.addfile(info, io.BytesIO(data))


def main(argv: list[str]) -> int:
    if len(argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    package, bundle = Path(argv[1]), Path(argv[2])
    for path in (package, bundle):
        if not path.is_file():
            die(f"no {path}")

    with tarfile.open(bundle, "r") as src:
        names = src.getnames()
        if names[:2] != ["manifest.json", "sonix_player"]:
            die(f"{bundle} is not a bundle: it starts with {names[:2]}")
        manifest = src.extractfile("manifest.json").read()
        entries = src.getmembers()[2:]
        order = [m.name for m in entries]
        members = {m.name: src.extractfile(m).read() for m in entries}
        modes = {m.name: m.mode & 0o777 for m in entries}

    with tarfile.open(package, "r") as src:
        existing = [m.name for m in src.getmembers()]
        if existing != ["manifest.json", "sonix_player"]:
            die(f"{package} is not a player package: {existing}")
        pkg_manifest = src.extractfile("manifest.json").read()
        player = src.extractfile("sonix_player").read()

    tmp = package.with_suffix(package.suffix + ".tmp")
    with tarfile.open(tmp, "w", format=tarfile.USTAR_FORMAT) as out:
        add(out, "manifest.json", pkg_manifest, 0o644)
        add(out, "sonix_player", player, 0o755)
        add(out, "bundle.json", manifest, 0o644)
        for name in order:
            add(out, "res/" + name, members[name], modes[name])
    tmp.replace(package)

    print(f"embed_bundle: {package} now carries {len(order)} files of {bundle.name} "
          f"({package.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
