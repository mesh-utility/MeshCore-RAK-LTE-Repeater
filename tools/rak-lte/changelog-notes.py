#!/usr/bin/env python3
"""Extract one version's release notes from CHANGELOG.md for the GitHub release body.

Usage: changelog-notes.py <version-or-tag> [--changelog CHANGELOG.md] [--channel beta|stable] [-o FILE]

Prints the body of the section whose heading is "## [<version>]" (the tag without a
leading "v", e.g. "1.0.0" or "1.0.0-beta.9"), up to the next "## " heading.
The version must match exactly, so "1.0.0" never picks up "1.0.0-beta.9".
If no matching section exists, prints a short generic note instead (exit status 0).
"""
import argparse
import os
import re
import sys


def extract(changelog_text, version):
    version = version.strip()
    if version.startswith("v"):
        version = version[1:]
    heading = re.compile(r"^##\s+\[" + re.escape(version) + r"\](?:\s|$)")
    lines = changelog_text.splitlines()
    start = None
    for i, line in enumerate(lines):
        if heading.match(line):
            start = i + 1
            break
    if start is None:
        return None
    end = len(lines)
    for j in range(start, len(lines)):
        if lines[j].startswith("## "):
            end = j
            break
    body = "\n".join(lines[start:end]).strip()
    return body or None


def fallback(version, channel):
    version = version[1:] if version.startswith("v") else version
    kind = "Beta build" if channel == "beta" else f"Stable release {version}"
    if channel == "beta":
        kind = f"Beta build {version}"
    return (f"{kind}. Flash the .uf2 or .zip by USB, or update over LTE "
            "(signed manifest: rak-lte.manifest).")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("version", help="release tag or version, e.g. v1.0.0")
    here = os.path.dirname(os.path.abspath(__file__))
    ap.add_argument("--changelog", default=os.path.join(here, "..", "..", "CHANGELOG.md"))
    ap.add_argument("--channel", choices=["beta", "stable"], default=None)
    ap.add_argument("-o", "--output", default=None)
    args = ap.parse_args()

    version = args.version.strip()
    bare = version[1:] if version.startswith("v") else version
    channel = args.channel or ("beta" if re.search(r"-(beta|alpha|rc)", bare) else "stable")

    notes = None
    try:
        with open(args.changelog, encoding="utf-8") as f:
            notes = extract(f.read(), bare)
    except OSError as e:
        print(f"changelog-notes: cannot read {args.changelog}: {e}", file=sys.stderr)
    if notes is None:
        print(f"changelog-notes: no CHANGELOG.md section for [{bare}]; using fallback notes", file=sys.stderr)
        notes = fallback(bare, channel)
    else:
        print(f"changelog-notes: using CHANGELOG.md section [{bare}] ({len(notes)} chars)", file=sys.stderr)
    notes += "\n"
    if args.output:
        with open(args.output, "w", encoding="utf-8") as f:
            f.write(notes)
    else:
        sys.stdout.write(notes)


if __name__ == "__main__":
    main()
