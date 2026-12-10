#!/usr/bin/env python3
"""Write a key=value OTA manifest for a MeshCore app image (.bin).

The .bin is the application only: the vector table is at byte 0, which the
nRF52840 runs at flash address 0x26000. Stdlib only.
"""

import argparse
import hashlib
import struct
import sys

APP_BASE = 0x26000
APP_MAX = 0xC7000
RAM_LO = 0x20000000
RAM_HI = 0x20040000


def die(msg):
    print("make-ota-manifest: " + msg, file=sys.stderr)
    sys.exit(1)


def check_image(blob):
    n = len(blob)
    if n <= 4096 or n > APP_MAX:
        die("size %d is not in (4096, 0xC7000]" % n)
    if n < 8:
        die("image shorter than a vector table")
    sp, reset = struct.unpack_from("<II", blob, 0)
    if (sp & 3) or sp < RAM_LO or sp > RAM_HI:
        die("stack pointer 0x%08x is not in RAM and 4-byte aligned" % sp)
    if (reset & 1) == 0:
        die("reset vector 0x%08x is even" % reset)
    tgt = reset & ~1
    if tgt < APP_BASE or tgt >= APP_BASE + n:
        die("reset vector 0x%08x is outside the image" % reset)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("firmware", help="app firmware.bin (vector table at offset 0)")
    p.add_argument("--version", required=True, help="version string, at most 31 chars")
    p.add_argument("--build", required=True, help="git short sha")
    p.add_argument("--url", required=True, help="https URL of the raw .bin")
    p.add_argument("--board", default="RAK_4631_repeater_lte")
    p.add_argument("-o", dest="out", help="write this path instead of stdout")
    args = p.parse_args()

    if not args.version or len(args.version) > 31:
        die("version must be 1..31 characters")
    if not args.build or len(args.build) > 16:
        die("build sha must be 1..16 characters")
    if not args.url.startswith("https://") or len(args.url) < 12:
        die("url must be https")
    if any(c <= " " or ord(c) >= 127 for c in args.url):
        die("url has whitespace or non-ascii")

    with open(args.firmware, "rb") as f:
        blob = f.read()
    check_image(blob)
    digest = hashlib.sha256(blob).hexdigest()
    text = (
        "board=%s\n"
        "version=%s\n"
        "build=%s\n"
        "size=%d\n"
        "sha256=%s\n"
        "url=%s\n"
    ) % (args.board, args.version, args.build, len(blob), digest, args.url)
    if args.out:
        with open(args.out, "w", encoding="ascii", newline="\n") as f:
            f.write(text)
    else:
        sys.stdout.write(text)


if __name__ == "__main__":
    main()
