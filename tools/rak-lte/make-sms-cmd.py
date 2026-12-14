#!/usr/bin/env python3
"""Print one HMAC-SHA512 SMS body. Never prints the key.

Body: rak <counter> <canonical cmd> <16 hex>

MAC is the first 16 hex chars of HMAC-SHA512(key, "rak|<counter>|<cmd>").
The counter digits are used exactly as given. The command is lowercased and
internal whitespace is collapsed before the MAC, which is what the firmware
checks.

Key: --key-file, or the SMS_KEY environment variable. 16..64 characters.

`auto on` and `auto off` set `lte.ota.auto`. They do not change `lte.ota.check`
(the hours between auto checks, 1..720, default 24).
"""

import argparse
import hashlib
import hmac
import os
import sys

ALLOWED = (
    "update check",
    "update start",
    "checkin",
    "loc",
    "auto on",
    "auto off",
)


def die(msg):
    print("make-sms-cmd: " + msg, file=sys.stderr)
    sys.exit(1)


def canonical(cmd):
    parts = cmd.split()
    return " ".join(p.lower() for p in parts)


def load_key(path):
    if path:
        try:
            with open(path, "r", encoding="utf-8", errors="replace") as f:
                raw = f.read()
        except OSError:
            die("cannot read key file")
    else:
        raw = os.environ.get("SMS_KEY", "")
    key = raw.strip("\r\n")
    if len(key) < 16 or len(key) > 64:
        die("key must be 16..64 characters")
    return key


def mac16(key, counter_digits, cmd):
    msg = ("rak|%s|%s" % (counter_digits, cmd)).encode("utf-8")
    dig = hmac.new(key.encode("utf-8"), msg, hashlib.sha512).digest()
    return dig[:8].hex()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--key-file", help="secret file (or set SMS_KEY). Never printed.")
    p.add_argument("--counter", required=True, help="decimal uint32, digits kept as written")
    p.add_argument("--cmd", required=True, help='one of: update check|start, checkin, loc, auto on|off')
    args = p.parse_args()
    if not args.counter.isdigit() or len(args.counter) > 10 or int(args.counter) > 0xFFFFFFFF:
        die("counter must be a decimal uint32")
    cmd = canonical(args.cmd)
    if cmd not in ALLOWED:
        die("cmd not allowed")
    key = load_key(args.key_file)
    print("rak %s %s %s" % (args.counter, cmd, mac16(key, args.counter, cmd)))


if __name__ == "__main__":
    main()
