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
    seq=<decimal>\\n         only when a seq is present
    next_pub=<64 hex>\\n     only when --next-pub is set, after seq

Without --key the output is unsigned. --verify checks a manifest and never
prints a seed. --seq defaults to `git rev-list --count HEAD` (0 if git
fails). --no-seq omits the field so an older verifier still accepts it.
--version defaults to FORK_VERSION in variants/rak4631/platformio.ini.
"""

import argparse
import hashlib
import os
import re
import struct
import subprocess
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


def canonical(board, version, build, size, sha_hex, url, seq=None, next_pub=None):
    text = (
        "rak-lte-ota-v1\n"
        "board=%s\n"
        "version=%s\n"
        "build=%s\n"
        "size=%d\n"
        "sha256=%s\n"
        "url=%s\n"
    ) % (board, version, build, int(size), sha_hex, url)
    if seq is not None:
        text += "seq=%d\n" % int(seq)
    if next_pub:
        text += "next_pub=%s\n" % next_pub
    return text


def repo_root():
    return os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))


def fork_version():
    path = os.path.join(repo_root(), "variants", "rak4631", "platformio.ini")
    try:
        with open(path, "r", encoding="utf-8") as f:
            text = f.read()
    except OSError:
        die("cannot read variants/rak4631/platformio.ini")
    match = re.search(r"FORK_VERSION\s*=\s*'\"([^\"]+)\"'", text)
    if not match:
        match = re.search(r'FORK_VERSION\s*=\s*\\"([^"\\]+)\\"', text)
    if not match or not match.group(1) or len(match.group(1)) > 31:
        die("FORK_VERSION missing in platformio.ini")
    return match.group(1)


def parse_next_pub(spec):
    raw = "".join(spec.split()).lower()
    if len(raw) != 64:
        die("next_pub must be 64 hex characters")
    try:
        bytes.fromhex(raw)
    except ValueError:
        die("next_pub must be 64 hex characters")
    return raw


def git_seq():
    try:
        proc = subprocess.run(
            ["git", "rev-list", "--count", "HEAD"],
            capture_output=True,
            text=True,
            timeout=15,
            check=False,
        )
    except (OSError, subprocess.SubprocessError):
        proc = None
    raw = ""
    if proc is not None and proc.returncode == 0:
        raw = (proc.stdout or "").strip()
    if raw.isdigit():
        return int(raw)
    print("make-ota-manifest: git rev-list failed, seq=0", file=sys.stderr)
    return 0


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
    seq = None
    if "seq" in fields:
        if not fields["seq"].isdigit() or len(fields["seq"]) > 10:
            print("FAIL")
            return 1
        seq = int(fields["seq"], 10)
        if seq > 0xFFFFFFFF:
            print("FAIL")
            return 1
    next_pub = None
    if "next_pub" in fields:
        raw = "".join(fields["next_pub"].split()).lower()
        if len(raw) != 64:
            print("FAIL")
            return 1
        try:
            bytes.fromhex(raw)
        except ValueError:
            print("FAIL")
            return 1
        next_pub = raw
    pub = read_pub(pub_spec)
    msg = canonical(fields["board"], fields["version"], fields["build"], size, sha, fields["url"], seq, next_pub)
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
    p.add_argument("--version", default=None, help="version string, at most 31 chars (default: FORK_VERSION)")
    p.add_argument("--build", required=True, help="git short sha")
    p.add_argument("--url", required=True, help="https URL of the raw .bin (max 255)")
    p.add_argument("--board", default="RAK_4631_repeater_lte")
    p.add_argument("--seq", type=int, default=None, help="monotonic seq (default: git rev-list --count HEAD)")
    p.add_argument("--no-seq", action="store_true", help="omit seq so the signature matches a pre-seq manifest")
    p.add_argument("--next-pub", default=None, help="optional 64 hex pubkey to install when this image is flashed")
    p.add_argument("-o", dest="out", help="write this path instead of stdout")
    p.add_argument("--key", help="seed file (64 hex chars). Appends sig= over the canonical message.")
    args = p.parse_args()

    if args.no_seq and args.seq is not None:
        die("--seq and --no-seq together")
    version = args.version if args.version else fork_version()
    if not version or len(version) > 31:
        die("version must be 1..31 characters")
    next_pub = parse_next_pub(args.next_pub) if args.next_pub else None
    if not args.build or len(args.build) > 16:
        die("build sha must be 1..16 characters")
    if not args.url.startswith("https://") or len(args.url) < 12 or len(args.url) > 255:
        die("url must be https and at most 255 characters")
    if any(c <= " " or ord(c) >= 127 for c in args.url):
        die("url has whitespace or non-ascii")
    if len(args.board) < 1 or len(args.board) > 39:
        die("board must be 1..39 characters")
    seq = None
    if not args.no_seq:
        seq = git_seq() if args.seq is None else args.seq
        if seq < 0 or seq > 0xFFFFFFFF:
            die("seq out of range")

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
    ) % (args.board, version, args.build, len(blob), digest, args.url)
    if seq is not None:
        text += "seq=%d\n" % seq
    if next_pub:
        text += "next_pub=%s\n" % next_pub
    if args.key:
        seed = read_seed(args.key)
        msg = canonical(args.board, version, args.build, len(blob), digest, args.url, seq, next_pub)
        sig = ota_ed25519.sign(seed, msg.encode("ascii"))
        text += "sig=%s\n" % sig.hex()
    image = os.path.basename(args.firmware)
    beta = "https://github.com/just-stuff-tm/MeshCore-RAK-LTE-Repeater/releases/download/beta/rak-lte.manifest"
    print("release recipe:", file=sys.stderr)
    print("  1. Prerelease tag v%s assets: %s, the .zip, and the .uf2." % (version, image), file=sys.stderr)
    print("     Manifest url= points at that immutable .bin.", file=sys.stderr)
    print("  2. Rolling prerelease tag beta holds only rak-lte.manifest (replace it).", file=sys.stderr)
    print("     Default when lte.ota.url is empty and lte.ota.channel is beta:", file=sys.stderr)
    print("     %s" % beta, file=sys.stderr)
    print("  3. seq=%s must be greater than the running FW_OTA_SEQ." % (
        "omitted (refused unless force)" if seq is None else str(seq)), file=sys.stderr)
    print("  Future stable: tag stable and lte.ota.channel stable. No releases/latest.", file=sys.stderr)
    print("  Fallback if the modem rejects a long redirect: host both files on", file=sys.stderr)
    print("  raw.githubusercontent.com or GitHub Pages (no redirect, ISRG chain).", file=sys.stderr)
    if args.out:
        with open(args.out, "w", encoding="ascii", newline="\n") as f:
            f.write(text)
    else:
        sys.stdout.write(text)


if __name__ == "__main__":
    main()
