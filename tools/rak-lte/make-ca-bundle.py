#!/usr/bin/env python3
"""Build examples/simple_repeater/lte/CaBundle.h from the system trust store.

Reads public CA PEMs by subject CN. No network. No private keys.
The header is a const flash string plus the Quectel XOR-16 of those bytes.
"""

import argparse
import datetime
import hashlib
import os
import subprocess
import sys

# Exact CN. "GlobalSign Root CA" must not match "GlobalSign Root CA - R3".
WANTED = [
    "USERTrust ECC Certification Authority",
    "ISRG Root X1",
    "GTS Root R4",
    "GlobalSign Root CA",
]
OPTIONAL = [
    ("ISRG Root X2", 4096),  # include when the PEM is at most this many bytes
]

ROOTS = [
    "/usr/share/ca-certificates",
    "/etc/ssl/certs",
]


def die(msg):
    print("make-ca-bundle: " + msg, file=sys.stderr)
    sys.exit(1)


def openssl_x509(path, *args):
    try:
        proc = subprocess.run(
            ["openssl", "x509", "-in", path, *args],
            check=False,
            capture_output=True,
            text=True,
        )
    except OSError:
        return None
    if proc.returncode != 0:
        return None
    return proc.stdout or ""


def cert_cn(path):
    text = openssl_x509(path, "-noout", "-subject", "-nameopt", "RFC2253")
    if not text:
        return None
    # subject=CN=...,O=...
    line = text.strip()
    if line.lower().startswith("subject="):
        line = line.split("=", 1)[1].strip()
    # CN may not be first. Split on unescaped commas is enough for these CAs.
    parts = []
    cur = ""
    esc = False
    for ch in line:
        if esc:
            cur += ch
            esc = False
            continue
        if ch == "\\":
            esc = True
            cur += ch
            continue
        if ch == ",":
            parts.append(cur.strip())
            cur = ""
            continue
        cur += ch
    if cur.strip():
        parts.append(cur.strip())
    for p in parts:
        if p.startswith("CN="):
            return p[3:].strip()
    return None


def read_pem(path):
    try:
        with open(path, "r", encoding="ascii", errors="strict") as f:
            text = f.read()
    except (OSError, UnicodeError):
        return None
    if "BEGIN CERTIFICATE" not in text:
        return None
    if not text.endswith("\n"):
        text += "\n"
    return text


def quectel_xor16(data):
    x = 0
    i = 0
    n = len(data)
    while i + 1 < n:
        x ^= (data[i] << 8) | data[i + 1]
        i += 2
    if i < n:
        x ^= data[i] << 8
    return x & 0xFFFF


def not_after(path):
    text = openssl_x509(path, "-noout", "-enddate")
    if not text:
        return ""
    line = text.strip()
    if line.startswith("notAfter="):
        line = line.split("=", 1)[1].strip()
    return line


def fingerprint(path):
    text = openssl_x509(path, "-noout", "-fingerprint", "-sha256")
    if not text:
        return ""
    line = text.strip()
    if "=" in line:
        line = line.split("=", 1)[1].strip()
    return line


def walk_certs():
    found = []
    seen = set()
    for root in ROOTS:
        if not os.path.isdir(root):
            continue
        for dirpath, _dirs, files in os.walk(root):
            for name in sorted(files):
                path = os.path.join(dirpath, name)
                if not os.path.isfile(path):
                    continue
                # Skip hashed duplicates once we already have the CN from a named file.
                cn = cert_cn(path)
                if not cn or cn in seen:
                    continue
                pem = read_pem(path)
                if not pem:
                    continue
                seen.add(cn)
                found.append((cn, path, pem))
    return found


def c_string(pem):
    lines = []
    for line in pem.splitlines():
        lines.append('  "%s\\n"' % line.replace("\\", "\\\\").replace('"', '\\"'))
    return "\n".join(lines)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    default_out = os.path.normpath(
        os.path.join(here, "..", "..", "examples", "simple_repeater", "lte", "CaBundle.h")
    )
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("-o", dest="out", default=default_out, help="header path")
    args = p.parse_args()

    pool = {cn: (path, pem) for cn, path, pem in walk_certs()}
    chosen = []
    for cn in WANTED:
        if cn not in pool:
            die("missing CA in the system store: " + cn)
        chosen.append((cn, pool[cn][0], pool[cn][1]))
    for cn, limit in OPTIONAL:
        if cn not in pool:
            print("make-ca-bundle: skip optional (not in store): " + cn, file=sys.stderr)
            continue
        pem = pool[cn][1]
        if len(pem.encode("ascii")) > limit:
            print("make-ca-bundle: skip optional (larger than %d): %s" % (limit, cn), file=sys.stderr)
            continue
        chosen.append((cn, pool[cn][0], pem))

    blob = "".join(pem for _cn, _path, pem in chosen).encode("ascii")
    xor16 = quectel_xor16(blob)
    sha = hashlib.sha256(blob).hexdigest()

    comments = []
    for cn, path, pem in chosen:
        fp = fingerprint(path)
        end = not_after(path)
        comments.append("// %s | sha256 %s | notAfter %s" % (cn, fp, end))

    body = []
    body.append("// Generated by tools/rak-lte/make-ca-bundle.py. Do not edit.")
    body.append("// Public roots from this machine's trust store. Const, for flash.")
    body.append("// Bundle sha256 %s" % sha)
    body.append("// Bundle xor16 %04x  bytes %d" % (xor16, len(blob)))
    body.extend(comments)
    body.append("#pragma once")
    body.append("")
    body.append("static const char kCaBundlePem[] =")
    for cn, _path, pem in chosen:
        body.append("  /* %s */" % cn)
        body.append(c_string(pem))
    body.append(";")
    body.append("static const unsigned kCaBundleLen = sizeof(kCaBundlePem) - 1;")
    body.append("static const unsigned kCaBundleXor16 = 0x%04xu;" % xor16)
    body.append('static const char kCaBundleSha256[] = "%s";' % sha)
    body.append("")
    text = "\n".join(body)
    out_dir = os.path.dirname(args.out)
    if out_dir and not os.path.isdir(out_dir):
        die("output directory missing: " + out_dir)
    with open(args.out, "w", encoding="ascii", newline="\n") as f:
        f.write(text)
    print("make-ca-bundle: %d certs, %d bytes, xor16 %04x -> %s" % (len(chosen), len(blob), xor16, args.out))


if __name__ == "__main__":
    main()
