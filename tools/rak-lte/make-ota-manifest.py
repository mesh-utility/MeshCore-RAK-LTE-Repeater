#!/usr/bin/env python3
"""Write a key=value OTA manifest for a MeshCore app image (.bin).

The .bin is the application only: the vector table is at byte 0, which the
nRF52840 runs at flash address 0x26000. Stdlib only.

With --key <seed file> the file gains a 'sig=<128 hex>' line over the
canonical message (not the raw file bytes):

    rak-lte-ota-v1\n
    board=<board>\n
    version=<version>\n
    build=<build>\n
    size=<decimal>\n
    sha256=<64 lowercase hex>\n
    url=<url>\n
    seq=<decimal>\n         only when a seq is present
    next_pub=<64 hex>\n     only when --next-pub is set, after seq

Optional binary delta OTA metadata (--delta, --delta-from, --delta-url) adds:

    delta_from_size=<decimal>\n
    delta_from_sha256=<64 lowercase hex>\n
    delta_size=<decimal>\n
    delta_sha256=<64 lowercase hex>\n
    delta_url=<url>\n
    delta_sig=<128 hex>\n   when --key is set, over rak-lte-ota-delta-v1

Because sig= still covers only rak-lte-ota-v1 and older firmware ignores
unknown keys, beta.5-beta.7 devices verify sig= unchanged and download the
full .bin while delta-capable firmware verifies delta_sig= and downloads the
delta patch.

Without --key the output is unsigned. --verify checks a manifest and never
prints a seed. --seq defaults to 'git rev-list --count HEAD' (0 if git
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
LEGACY_MANIFEST_LIMIT = 1025   # legacy firmware rejects a manifest of 1025 bytes or more
V2_MANIFEST_LIMIT = 2048       # OTA_MANIFEST_MAX_BYTES in multi-delta firmware
MAX_DELTAS = 4                 # legacy block + d2..d4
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


def check_delta_patch(patch_blob, base_size, target_size):
    if len(patch_blob) <= 16 or len(patch_blob) > APP_MAX:
        die("delta size %d is not in (16, 0xC7000]" % len(patch_blob))
    magic, flags, reserved, bsz, tsz = struct.unpack_from("<4sB3sII", patch_blob, 0)
    if magic != b"RKD1":
        die("delta file does not start with RKD1 magic")
    if flags not in (0, 1) or reserved != b"\x00\x00\x00":
        die("delta file has unsupported flags/reserved header bytes")
    if bsz != base_size:
        die("delta header base_size %d != --delta-from size %d" % (bsz, base_size))
    if tsz != target_size:
        die("delta header target_size %d != firmware size %d" % (tsz, target_size))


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


def delta_canonical(board, version, build, size, sha_hex, seq,
                    delta_from_size, delta_from_sha256, delta_size, delta_sha256, delta_url):
    text = (
        "rak-lte-ota-delta-v1\n"
        "board=%s\n"
        "version=%s\n"
        "build=%s\n"
        "size=%d\n"
        "sha256=%s\n"
    ) % (board, version, build, int(size), sha_hex)
    if seq is not None:
        text += "seq=%d\n" % int(seq)
    text += (
        "delta_from_size=%d\n"
        "delta_from_sha256=%s\n"
        "delta_size=%d\n"
        "delta_sha256=%s\n"
        "delta_url=%s\n"
    ) % (int(delta_from_size), delta_from_sha256, int(delta_size), delta_sha256, delta_url)
    return text


def extra_delta_canonical(board, version, build, size, sha_hex, seq, index,
                         delta_from_size, delta_from_sha256, delta_size, delta_sha256, loc):
    text = (
        "rak-lte-ota-delta-v2\n"
        "board=%s\n"
        "version=%s\n"
        "build=%s\n"
        "size=%d\n"
        "sha256=%s\n"
    ) % (board, version, build, int(size), sha_hex)
    if seq is not None:
        text += "seq=%d\n" % int(seq)
    text += (
        "index=%d\n"
        "delta_from_size=%d\n"
        "delta_from_sha256=%s\n"
        "delta_size=%d\n"
        "delta_sha256=%s\n"
        "delta_url=%s\n"
    ) % (int(index), int(delta_from_size), delta_from_sha256, int(delta_size), delta_sha256, loc)
    return text


def extra_file_ok(s):
    if not s or len(s) < 7 or len(s) > 120 or not s.endswith(".delta") or s.startswith("."):
        return False
    if ".." in s:
        return False
    return all(c.isascii() and (c.isalnum() or c in "._-") for c in s)


def parse_extra_spec(spec):
    parts = spec.split(",")
    if len(parts) != 3 or not all(x.strip() for x in parts):
        die("--extra-delta must be PATCH,BASE_BIN,URL_OR_FILE")
    return [x.strip() for x in parts]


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


def check_url(u, label):
    if not u.startswith("https://") or len(u) < 12 or len(u) > 255:
        die("%s must be https and at most 255 characters" % label)
    if any(c <= " " or ord(c) >= 127 or c == '"' for c in u):
        die("%s has whitespace, quote, or non-ascii" % label)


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
    delta_sig = None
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
        elif key == "delta_sig":
            delta_sig = val
        elif key:
            fields[key] = val
    return fields, sig, delta_sig


def verify_manifest(path, pub_spec):
    try:
        with open(path, "r", encoding="ascii", errors="replace") as f:
            text = f.read()
    except OSError:
        die("cannot read manifest")
    fields, sig, delta_sig = parse_manifest(text)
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
    if not ota_ed25519.verify(pub, sig_b, msg.encode("ascii")):
        print("FAIL")
        return 1

    delta_keys = ("delta_from_size", "delta_from_sha256", "delta_size", "delta_sha256", "delta_url")
    has_any_delta = any(k in fields for k in delta_keys) or (delta_sig is not None)
    if has_any_delta:
        if any(k not in fields for k in delta_keys) or not delta_sig or len(delta_sig) != 128:
            print("FAIL")
            return 1
        try:
            dfs = int(fields["delta_from_size"], 10)
            ds = int(fields["delta_size"], 10)
            dfh = fields["delta_from_sha256"].lower()
            dh = fields["delta_sha256"].lower()
            bytes.fromhex(dfh)
            bytes.fromhex(dh)
            dsig_b = bytes.fromhex(delta_sig)
        except ValueError:
            print("FAIL")
            return 1
        if len(dfh) != 64 or len(dh) != 64:
            print("FAIL")
            return 1
        dmsg = delta_canonical(
            fields["board"], fields["version"], fields["build"], size, sha, seq,
            dfs, dfh, ds, dh, fields["delta_url"]
        )
        if not ota_ed25519.verify(pub, dsig_b, dmsg.encode("ascii")):
            print("FAIL")
            return 1

    # Extra multi-delta entries d2..d4 (only expected in rak-lte.v2.manifest).
    extra_sigs = {}
    idx = set()
    for line in text.splitlines():
        s = line.strip()
        m = re.match(r"^d([0-9]+)_sig=(.*)$", s)
        if m:
            extra_sigs[int(m.group(1))] = m.group(2).strip()
            idx.add(int(m.group(1)))
    for k in fields:
        m = re.match(r"^d([0-9]+)_sig$", k)
        if m:
            idx.add(int(m.group(1)))
    for n in sorted(idx):
        if n < 2 or n > MAX_DELTAS:
            print("FAIL")
            return 1
        keys = ["d%d_from_size" % n, "d%d_from_sha256" % n, "d%d_size" % n, "d%d_sha256" % n, "d%d_url" % n]
        if any(k not in fields for k in keys) or n not in extra_sigs:
            print("FAIL")
            return 1
        try:
            dfs = int(fields[keys[0]], 10)
            ds = int(fields[keys[2]], 10)
            dfh = fields[keys[1]].lower()
            dh = fields[keys[3]].lower()
            sig_b = bytes.fromhex(extra_sigs[n])
        except ValueError:
            print("FAIL")
            return 1
        loc = fields[keys[4]]
        if len(extra_sigs[n]) != 128 or len(dfh) != 64 or len(dh) != 64:
            print("FAIL")
            return 1
        if not (loc.startswith("https://") or extra_file_ok(loc)):
            print("FAIL")
            return 1
        dmsg = extra_delta_canonical(fields["board"], fields["version"], fields["build"], size, sha, seq, n,
                                     dfs, dfh, ds, dh, loc)
        if not ota_ed25519.verify(pub, sig_b, dmsg.encode("ascii")):
            print("FAIL")
            return 1

    print("ok")
    return 0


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
    p.add_argument("--delta", default=None, help="optional RKD1 .delta patch file (requires --delta-from and --delta-url)")
    p.add_argument("--delta-from", default=None, help="base firmware .bin used to build --delta")
    p.add_argument("--delta-url", default=None, help="https URL of the .delta patch (max 255)")
    p.add_argument("--extra-delta", action="append", default=[], metavar="PATCH,BASE_BIN,URL_OR_FILE",
                   help="additional delta for rak-lte.v2.manifest (repeatable; a bare file name is resolved next to the manifest)")
    p.add_argument("--v2-out", default=None, help="also write rak-lte.v2.manifest (legacy content plus signed d2.. entries)")
    p.add_argument("-o", dest="out", help="write this path instead of stdout")
    p.add_argument("--key", help="seed file (64 hex chars). Appends sig= (and delta_sig= when --delta is set).")
    args = p.parse_args()

    if args.no_seq and args.seq is not None:
        die("--seq and --no-seq together")
    version = args.version if args.version else fork_version()
    if not version or len(version) > 31:
        die("version must be 1..31 characters")
    next_pub = parse_next_pub(args.next_pub) if args.next_pub else None
    if not args.build or len(args.build) > 16:
        die("build sha must be 1..16 characters")
    check_url(args.url, "url")
    if len(args.board) < 1 or len(args.board) > 39:
        die("board must be 1..39 characters")
    seq = None
    if not args.no_seq:
        seq = git_seq() if args.seq is None else args.seq
        if seq < 0 or seq > 0xFFFFFFFF:
            die("seq out of range")

    delta_args = (args.delta, args.delta_from, args.delta_url)
    if any(delta_args) and not all(delta_args):
        die("--delta, --delta-from, and --delta-url must be provided together")

    with open(args.firmware, "rb") as f:
        blob = f.read()
    check_image(blob)
    digest = hashlib.sha256(blob).hexdigest()

    delta_info = None
    if args.delta:
        check_url(args.delta_url, "delta-url")
        with open(args.delta_from, "rb") as f:
            base_blob = f.read()
        check_image(base_blob)
        with open(args.delta, "rb") as f:
            patch_blob = f.read()
        check_delta_patch(patch_blob, len(base_blob), len(blob))
        delta_info = {
            "from_size": len(base_blob),
            "from_sha256": hashlib.sha256(base_blob).hexdigest(),
            "size": len(patch_blob),
            "sha256": hashlib.sha256(patch_blob).hexdigest(),
            "url": args.delta_url,
        }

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
    if delta_info:
        text += (
            "delta_from_size=%d\n"
            "delta_from_sha256=%s\n"
            "delta_size=%d\n"
            "delta_sha256=%s\n"
            "delta_url=%s\n"
        ) % (
            delta_info["from_size"],
            delta_info["from_sha256"],
            delta_info["size"],
            delta_info["sha256"],
            delta_info["url"],
        )
    if args.key:
        seed = read_seed(args.key)
        msg = canonical(args.board, version, args.build, len(blob), digest, args.url, seq, next_pub)
        sig = ota_ed25519.sign(seed, msg.encode("ascii"))
        text += "sig=%s\n" % sig.hex()
        if delta_info:
            dmsg = delta_canonical(
                args.board, version, args.build, len(blob), digest, seq,
                delta_info["from_size"], delta_info["from_sha256"],
                delta_info["size"], delta_info["sha256"], delta_info["url"]
            )
            dsig = ota_ed25519.sign(seed, dmsg.encode("ascii"))
            text += "delta_sig=%s\n" % dsig.hex()

    if len(text.encode("ascii")) >= LEGACY_MANIFEST_LIMIT:
        die("legacy manifest is %d bytes (>= %d); legacy firmware would reject it"
            % (len(text.encode("ascii")), LEGACY_MANIFEST_LIMIT))

    if args.v2_out:
        extras = []
        for spec in args.extra_delta:
            patch_p, base_p, loc = parse_extra_spec(spec)
            if loc.startswith("https://"):
                check_url(loc, "extra delta url")
            elif not extra_file_ok(loc):
                die("extra delta locator must be an https URL or a bare .delta file name")
            with open(base_p, "rb") as f:
                base_blob = f.read()
            check_image(base_blob)
            with open(patch_p, "rb") as f:
                patch_blob = f.read()
            check_delta_patch(patch_blob, len(base_blob), len(blob))
            extras.append({
                "from_size": len(base_blob),
                "from_sha256": hashlib.sha256(base_blob).hexdigest(),
                "size": len(patch_blob),
                "sha256": hashlib.sha256(patch_blob).hexdigest(),
                "loc": loc,
            })
        if (1 if delta_info else 0) + len(extras) > MAX_DELTAS:
            die("%d delta entries; firmware supports at most %d" % ((1 if delta_info else 0) + len(extras), MAX_DELTAS))
        # v2 = legacy manifest body, extra d<n> entries, then sig=, legacy delta_sig=, d<n>_sig=.
        # sig= covers the same canonical message as the legacy manifest.
        body0 = []
        legacy_sig = None
        legacy_dsig = None
        for line in text.splitlines():
            if line.startswith("sig="):
                legacy_sig = line
            elif line.startswith("delta_sig="):
                legacy_dsig = line
            else:
                body0.append(line)
        seed = read_seed(args.key) if args.key else None
        dropped = 0
        while True:
            body = list(body0)
            n = 2
            extra_sig_lines = []
            for ex in extras:
                body += [
                    "d%d_from_size=%d" % (n, ex["from_size"]),
                    "d%d_from_sha256=%s" % (n, ex["from_sha256"]),
                    "d%d_size=%d" % (n, ex["size"]),
                    "d%d_sha256=%s" % (n, ex["sha256"]),
                    "d%d_url=%s" % (n, ex["loc"]),
                ]
                if seed is not None:
                    dmsg = extra_delta_canonical(args.board, version, args.build, len(blob), digest, seq, n,
                                                 ex["from_size"], ex["from_sha256"], ex["size"], ex["sha256"], ex["loc"])
                    extra_sig_lines.append("d%d_sig=%s" % (n, ota_ed25519.sign(seed, dmsg.encode("ascii")).hex()))
                n += 1
            v2 = "\n".join(body) + "\n"
            if legacy_sig:
                v2 += legacy_sig + "\n"
            if legacy_dsig:
                v2 += legacy_dsig + "\n"
            for l in extra_sig_lines:
                v2 += l + "\n"
            if len(v2.encode("ascii")) <= V2_MANIFEST_LIMIT or not extras:
                break
            extras.pop()
            dropped += 1
        if len(v2.encode("ascii")) > V2_MANIFEST_LIMIT:
            die("v2 manifest is %d bytes (> %d)" % (len(v2.encode("ascii")), V2_MANIFEST_LIMIT))
        if dropped:
            print("make-ota-manifest: dropped %d extra delta(s) to keep the v2 manifest within %d bytes"
                  % (dropped, V2_MANIFEST_LIMIT), file=sys.stderr)
        total = (1 if delta_info else 0) + len(extras)
        with open(args.v2_out, "w", encoding="ascii", newline="\n") as f:
            f.write(v2)
        print("make-ota-manifest: wrote %s (%d bytes, %d delta entries)" % (args.v2_out, len(v2.encode("ascii")), total),
              file=sys.stderr)
    elif args.extra_delta:
        die("--extra-delta requires --v2-out")

    image = os.path.basename(args.firmware)
    beta = "https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/beta/rak-lte.manifest"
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
