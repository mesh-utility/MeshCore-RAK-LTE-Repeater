#!/usr/bin/env python3
"""Choose the delta base releases for a RAK LTE release.

Usage: delta-bases.py <tag> <channel: beta|stable> [configured list]

Prints lines "<role> <tag>":
  legacy <tag>   base for the legacy delta_* block in rak-lte.manifest
  extra <tag>    additional bases, listed as d2.. in rak-lte.v2.manifest

Default base list: the previous published versioned release (newest by SemVer that is
older than <tag>) plus the latest published stable release older than <tag>, deduplicated.
A configured list (comma or space separated tags) replaces the default list.

Legacy choice (the base that firmware without multi-delta support most likely runs):
  stable channel: the latest stable base when there is one, else the previous release
  beta channel:   the previous published release
At most 4 bases are kept (legacy + d2..d4).
"""
import json
import os
import re
import subprocess
import sys

SEMVER = re.compile(r"^v([0-9]+)\.([0-9]+)\.([0-9]+)(?:-([0-9A-Za-z.-]+))?$")
MAX_BASES = 4


def parse(tag):
    m = SEMVER.match(tag)
    if not m:
        return None
    core = tuple(int(x) for x in m.group(1, 2, 3))
    pre = m.group(4).split(".") if m.group(4) else []
    return core, pre


def newer(a, b):
    (ca, pa), (cb, pb) = a, b
    if ca != cb:
        return ca > cb
    if not pa or not pb:
        return bool(pb) and not pa
    for x, y in zip(pa, pb):
        if x == y:
            continue
        xn, yn = x.isdigit(), y.isdigit()
        if xn and yn:
            return int(x) > int(y)
        if xn != yn:
            return yn
        return x > y
    return len(pa) > len(pb)


def choose(cur_tag, channel, releases, configured=None):
    """releases: list of dicts tagName, isDraft, isPrerelease. Returns (legacy, extras)."""
    cur = parse(cur_tag)
    older = []
    for r in releases:
        t = r.get("tagName") or ""
        if r.get("isDraft") or t == cur_tag:
            continue
        v = parse(t)
        if v is None:
            continue
        if cur is not None and not newer(cur, v):
            continue
        older.append((v, t, bool(r.get("isPrerelease"))))
    prev = None
    latest_stable = None
    for v, t, pre in older:
        if prev is None or newer(v, prev[0]):
            prev = (v, t)
        if not pre and "-" not in t and (latest_stable is None or newer(v, latest_stable[0])):
            latest_stable = (v, t)
    if configured:
        bases = []
        for t in configured:
            if t and t != cur_tag and t not in bases:
                bases.append(t)
    else:
        bases = []
        if prev:
            bases.append(prev[1])
        if latest_stable and latest_stable[1] not in bases:
            bases.append(latest_stable[1])
    if not bases:
        return None, []
    if channel == "stable" and latest_stable and latest_stable[1] in bases:
        legacy = latest_stable[1]
    elif prev and prev[1] in bases:
        legacy = prev[1]
    else:
        legacy = bases[0]
    extras = [b for b in bases if b != legacy][: MAX_BASES - 1]
    return legacy, extras


def main():
    if len(sys.argv) < 3:
        print(__doc__, file=sys.stderr)
        return 2
    tag, channel = sys.argv[1], sys.argv[2]
    cfg = []
    if len(sys.argv) > 3 and sys.argv[3].strip():
        cfg = [x.strip() for x in re.split(r"[,\s]+", sys.argv[3]) if x.strip()]
    repo = os.environ.get("GITHUB_REPOSITORY", "mesh-utility/MeshCore-RAK-LTE-Repeater")
    raw = subprocess.check_output(
        ["gh", "release", "list", "--repo", repo, "--limit", "100",
         "--json", "tagName,isDraft,isPrerelease"], text=True)
    legacy, extras = choose(tag, channel, json.loads(raw), cfg)
    if legacy:
        print("legacy " + legacy)
    for e in extras:
        print("extra " + e)
    return 0


if __name__ == "__main__":
    sys.exit(main())
