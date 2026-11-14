#!/usr/bin/env python3
"""Compares a folder of mods against the installed mods folder: which ones are new?

A mod is a folder holding exactly one .modfile (intro.modfile ignored; hidden
folders are skipped).  Two mods are the same when their Spine files (.skel,
.json, .atlas, .png; by name and content) match; previews, notes and the folder
name don't count.  Prints the mods of SOURCE that have no identical copy under
INSTALLED, grouped by target, and can copy them.

    python3 mod_overlap.py <source-folder> [installed-folder] [--copy-to DIR]

INSTALLED defaults to the game's Documents/mods under PlayCover.  --copy-to
copies each new mod (its folder, keeping the path below SOURCE) into DIR, which
can be the mods folder itself, after which a Rescan in the manager picks them up.
"""
import argparse
import hashlib
import os
import shutil
import sys
from collections import defaultdict

DEFAULT_INSTALLED = os.path.expanduser(
    "~/Library/Containers/com.neowizgames.game.browndust2ios/Data/Documents/mods")
SPINE_EXT = {".skel", ".json", ".atlas", ".png"}


def is_modfile(name: str) -> bool:
    l = name.lower()
    return l.endswith(".modfile") and l != "intro.modfile"


def mods(root: str) -> list[tuple[str, str, str]]:
    """[(relative folder, target, content fingerprint)] for every mod folder under root."""
    out = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if not d.startswith(".")]
        mfs = [f for f in filenames if is_modfile(f)]
        if len(mfs) != 1:
            continue
        h = hashlib.sha256()
        for f in sorted(filenames, key=str.lower):
            if os.path.splitext(f)[1].lower() not in SPINE_EXT:
                continue
            p = os.path.join(dirpath, f)
            h.update(f.lower().encode())
            h.update(str(os.path.getsize(p)).encode())
            with open(p, "rb") as fh:
                for chunk in iter(lambda: fh.read(1 << 20), b""):
                    h.update(chunk)
        out.append((os.path.relpath(dirpath, root), mfs[0][:-len(".modfile")].lower(), h.hexdigest()))
    return out


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("source", help="folder with the mods to check (e.g. an unpacked mod pack)")
    ap.add_argument("installed", nargs="?", default=DEFAULT_INSTALLED,
                    help=f"the installed mods folder (default: {DEFAULT_INSTALLED})")
    ap.add_argument("--copy-to", metavar="DIR", help="copy the new mods there (path below SOURCE kept)")
    a = ap.parse_args()
    for d in (a.source, a.installed):
        if not os.path.isdir(d):
            ap.error(f"not a folder: {d}")

    inst = mods(a.installed)
    src = mods(a.source)
    have = {h for _, _, h in inst}
    targets_have = defaultdict(int)
    for _, t, _ in inst:
        targets_have[t] += 1
    new = [(rel, t, h) for rel, t, h in src if h not in have]
    seen = set()
    uniq = []
    for rel, t, h in new:            # the same mod packed twice in SOURCE counts once
        if h not in seen:
            seen.add(h)
            uniq.append((rel, t, h))
    print(f"installed: {len(inst)} mods ({len(targets_have)} targets)   source: {len(src)} mods   "
          f"identical copies already installed: {len(src) - len(new)}   new: {len(uniq)}")
    by_target = defaultdict(list)
    for rel, t, _ in uniq:
        by_target[t].append(rel)
    for t in sorted(by_target):
        tag = f"({targets_have[t]} installed for this target)" if targets_have[t] else "(target not modded yet)"
        print(f"\n{t} {tag}")
        for rel in sorted(by_target[t]):
            print(f"  {rel}")
    if a.copy_to and uniq:
        n = 0
        for rel, _, _ in uniq:
            dst = os.path.join(a.copy_to, rel)
            if os.path.exists(dst):
                print(f"skip (exists): {dst}", file=sys.stderr)
                continue
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copytree(os.path.join(a.source, rel), dst)
            n += 1
        print(f"\ncopied {n} mod folder(s) to {a.copy_to}")


if __name__ == "__main__":
    main()
