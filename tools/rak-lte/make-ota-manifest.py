#!/usr/bin/env python3
"""Write a key=value OTA manifest for a MeshCore app image (.bin).

The .bin is the application only: the vector table is at byte 0, which the
nRF52840 runs at flash address 0x26000. Stdlib only.

With --key <seed file> the file gains a last line `sig=<128 hex>`. The
signature is over the canonical message (not the raw file bytes):

    rak-lte-ota-v1\\n
    board=<board>\\n
    version=<version>\\n
    build=<build>\\n
    size=<decimal>\\n
    sha256=<64 lowercase hex>\\n
    url=<url>\\n

Without --key the output is unsigned, same as before. --verify checks a
manifest file and never prints a seed.
"""

import argparse
import hashlib
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ota_ed25519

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


def canonical(board, version, build, size, sha_hex, url):
    return (
        "rak-lte-ota-v1\n"
        "board=%s\n"
        "version=%s\n"
        "build=%s\n"
        "size=%d\n"
        "sha256=%s\n"
        "url=%s\n"
    ) % (board, version, build, int(size), sha_hex, url)


def read_seed(path):
    try:
        with open(path, "rb") as f:
            raw = f.read()
    except OSError:
        die("bad seed file")
    text = raw.decode("ascii", "replace")
    hexonly = "".join(text.split())
    if len(hexonly) != 64:
        die("bad seed file")
    try:
        seed = bytes.fromhex(hexonly)
    except ValueError:
        die("bad seed file")
    if len(seed) != 32:
        die("bad seed file")
    return seed


def read_pub(spec):
    raw = spec.strip()
    if len(raw) == 64:
        try:
            pub = bytes.fromhex(raw)
        except ValueError:
            pub = b""
        if len(pub) == 32:
            return pub
    if os.path.isfile(spec):
        try:
            with open(spec, "r", encoding="ascii", errors="replace") as f:
                text = "".join(f.read().split())
        except OSError:
            die("bad public key")
        if len(text) != 64:
            die("bad public key")
        try:
            pub = bytes.fromhex(text)
        except ValueError:
            die("bad public key")
        if len(pub) != 32:
            die("bad public key")
        return pub
    die("bad public key")


def parse_manifest(text):
    fields = {}
    sig = None
    for line in text.replace("\r\n", "\n").replace("\r", "\n").split("\n"):
        s = line.strip()
        if not s or s.startswith("#"):
            continue
        if "=" not in s:
            continue
        key, val = s.split("=", 1)
        key = key.strip()
        val = val.strip()
        if key == "sig":
            sig = val
        elif key:
            fields[key] = val
    return fields, sig


def verify_manifest(path, pub_spec):
    try:
        with open(path, "r", encoding="ascii", errors="replace") as f:
            text = f.read()
    except OSError:
        die("cannot read manifest")
    fields, sig = parse_manifest(text)
    need = ("board", "version", "build", "size", "sha256", "url")
    if any(k not in fields for k in need) or not sig:
        print("FAIL")
        return 1
    try:
        size = int(fields["size"], 10)
    except ValueError:
        print("FAIL")
        return 1
    sha = fields["sha256"].lower()
    if len(sig) != 128:
        print("FAIL")
        return 1
    try:
        sig_b = bytes.fromhex(sig)
    except ValueError:
        print("FAIL")
        return 1
    pub = read_pub(pub_spec)
    msg = canonical(fields["board"], fields["version"], fields["build"], size, sha, fields["url"])
    if ota_ed25519.verify(pub, sig_b, msg.encode("ascii")):
        print("ok")
        return 0
    print("FAIL")
    return 1


def main():
    if "--verify" in sys.argv:
        p = argparse.ArgumentParser(description="Verify a signed OTA manifest.")
        p.add_argument("manifest", help="manifest file")
        p.add_argument("--verify", required=True, help="64 hex public key or a .pub file")
        args = p.parse_args()
        sys.exit(verify_manifest(args.manifest, args.verify))

    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("firmware", help="app firmware.bin (vector table at offset 0)")
    p.add_argument("--version", required=True, help="version string, at most 31 chars")
    p.add_argument("--build", required=True, help="git short sha")
    p.add_argument("--url", required=True, help="https URL of the raw .bin")
    p.add_argument("--board", default="RAK_4631_repeater_lte")
    p.add_argument("-o", dest="out", help="write this path instead of stdout")
    p.add_argument("--key", help="seed file (64 hex chars). Appends sig= over the canonical message.")
    args = p.parse_args()

    if not args.version or len(args.version) > 31:
        die("version must be 1..31 characters")
    if not args.build or len(args.build) > 16:
        die("build sha must be 1..16 characters")
    if not args.url.startswith("https://") or len(args.url) < 12:
        die("url must be https")
    if any(c <= " " or ord(c) >= 127 for c in args.url):
        die("url has whitespace or non-ascii")
    if len(args.board) < 1 or len(args.board) > 39:
        die("board must be 1..39 characters")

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
    if args.key:
        seed = read_seed(args.key)
        msg = canonical(args.board, args.version, args.build, len(blob), digest, args.url)
        sig = ota_ed25519.sign(seed, msg.encode("ascii"))
        text += "sig=%s\n" % sig.hex()
    if args.out:
        with open(args.out, "w", encoding="ascii", newline="\n") as f:
            f.write(text)
    else:
        sys.stdout.write(text)


if __name__ == "__main__":
    main()
