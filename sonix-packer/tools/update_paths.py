#!/usr/bin/env python3
"""Keeps tools/update-paths.list: the paths this port has ever shipped.

The list is what makes "no leftovers" mechanical. A bundle carries a copy of it
as `known` in its manifest, alongside `files` -- the set that should exist after
the update. The applier on the device deletes whatever is `known` and is not in
`files`, so a device updated from any older version ends up with exactly the
current set: nothing from the past survives, nothing of the future is invented.

Which is why the list may only grow. A path dropped from it is a file that can
never be cleaned up again, because nothing on the device would know it was ever
ours. `check` refuses that, and CI runs it against the previous tag.

    update_paths.py check [--against REF]   # unique, sorted, nothing forbidden,
                                            # every path of REF still here
    update_paths.py add PATH...             # append, keeping the order
    update_paths.py emit [--json]           # the list, for a manifest
    update_paths.py diff --tree DIR         # what DIR has that the list does not
                                            # and what the list claims but DIR
                                            # does not carry (the second is fine
                                            # only for paths no longer shipped)

Paths are relative to the rootfs, as the applier sees them on the device.

Not listed, deliberately (see the header of the .list for the reasoning): the
launcher and the boot path, and the file whose identity fields the applier
rewrites in place. `check` and `add` both refuse those.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LIST = ROOT / "sonix-packer" / "tools" / "update-paths.list"

# The paths that must never appear here, and the reason each one is refused.
# They are printed with the refusal: a bare "forbidden" leaves the next person
# guessing at the rule.
FORBIDDEN = {
    "usr/bin/sonix_player": "the launcher owns it and only an image or a package may change it",
    "usr/bin/sonix_launch": "the launcher is the way back from a bad update; only an image changes it",
    "usr/bin/sonix_player.sh": "the init script execs it before anything can recover; only an image changes it",
    "usr/resource/sonix/components/system-info.json": "the applier rewrites its identity fields in place",
}


def forbidden(path: str) -> str | None:
    if path in FORBIDDEN:
        return FORBIDDEN[path]
    if path.startswith("etc/init.d/"):
        return "init scripts run before anything can roll back; only an image changes them"
    return None


def read_list(path: Path = LIST) -> list[str]:
    if not path.exists():
        die(f"{path} is missing")
    out = []
    for n, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        text = line.strip()
        if not text or text.startswith("#"):
            continue
        if text.startswith("/"):
            die(f"{path}:{n}: '{text}' is absolute, and these are rootfs-relative")
        if ".." in Path(text).parts:
            die(f"{path}:{n}: '{text}' walks out of the tree")
        if text not in out:
            out.append(text)
    return out


def write_list(paths: list[str], path: Path = LIST) -> None:
    header = []
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith("#") or not line.strip():
            header.append(line)
        else:
            break
    while header and not header[-1].strip():
        header.pop()
    text = "\n".join(header) + "\n\n" + "\n".join(sorted(paths)) + "\n"
    path.write_text(text, encoding="utf-8")


def die(message: str) -> None:
    print(f"update_paths: {message}", file=sys.stderr)
    raise SystemExit(1)


def cmd_check(args: argparse.Namespace) -> int:
    paths = read_list()
    problems = []

    for path in paths:
        reason = forbidden(path)
        if reason:
            problems.append(f"{path}: {reason}")

    if paths != sorted(paths):
        problems.append("the list is not sorted; `add` keeps it in order and does it for you")

    if args.against:
        try:
            shown = subprocess.run(
                ["git", "-C", str(ROOT), "show", f"{args.against}:sonix-packer/tools/update-paths.list"],
                check=True,
                capture_output=True,
                text=True,
            ).stdout
        except subprocess.CalledProcessError:
            problems.append(f"cannot read the list as of {args.against}")
        else:
            before = [line.strip() for line in shown.splitlines() if line.strip() and not line.strip().startswith("#")]
            for path in before:
                if path not in paths:
                    problems.append(
                        f"{path} was shipped and has been dropped: the list may only grow, or that file can "
                        f"never be cleaned up again"
                    )

    if problems:
        print("update_paths: PROBLEMS:", file=sys.stderr)
        for problem in problems:
            print(f"  - {problem}", file=sys.stderr)
        return 1
    print(
        f"update_paths: {len(paths)} paths, unique, sorted, nothing forbidden"
        + (f", every path of {args.against} still here" if args.against else "")
    )
    return 0


def cmd_add(args: argparse.Namespace) -> int:
    paths = read_list()
    added = []
    for raw in args.paths:
        path = raw.strip().lstrip("./")
        if not path:
            continue
        reason = forbidden(path)
        if reason:
            die(f"{path}: {reason}")
        if path in paths:
            continue
        paths.append(path)
        added.append(path)
    if not added:
        print("update_paths: nothing new")
        return 0
    write_list(paths)
    for path in sorted(added):
        print(f"added {path}")
    return 0


def cmd_emit(args: argparse.Namespace) -> int:
    paths = read_list()
    if args.json:
        print(json.dumps(paths, ensure_ascii=False))
    else:
        print("\n".join(paths))
    return 0


def cmd_diff(args: argparse.Namespace) -> int:
    tree = Path(args.tree).resolve()
    if not tree.is_dir():
        die(f"{args.tree} is not a directory")
    paths = set(read_list())
    present = {str(p.relative_to(tree)) for p in tree.rglob("*") if p.is_file() or p.is_symlink()}
    untracked = sorted(present - paths)
    absent = sorted(paths - present)
    for path in untracked:
        print(f"untracked {path}")
    for path in absent:
        print(f"absent    {path}")
    print(f"update_paths: {len(present)} files in the tree, {len(paths)} in the list")
    return 0


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    check = sub.add_parser("check", help="the list is valid, and only grew since a ref")
    check.add_argument("--against", metavar="REF", help="a git ref whose list must be a subset of this one")
    check.set_defaults(func=cmd_check)

    add = sub.add_parser("add", help="append paths, keeping the list sorted")
    add.add_argument("paths", nargs="+")
    add.set_defaults(func=cmd_add)

    emit = sub.add_parser("emit", help="print the list")
    emit.add_argument("--json", action="store_true", help="as a JSON array, for a manifest")
    emit.set_defaults(func=cmd_emit)

    diff = sub.add_parser("diff", help="compare an extracted rootfs tree with the list")
    diff.add_argument("--tree", required=True, metavar="DIR")
    diff.set_defaults(func=cmd_diff)

    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
