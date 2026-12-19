# PlatformIO pre-script for the LTE repeater env.
# -D FORK_BUILD_ID="<git short sha>[-dirty]"  (or "unknown")
# -D FW_OTA_SEQ=<variants/rak4631/ota_seq if present, else git rev-list --count HEAD>  (or 0)
# -D FORK_BUILD_DATE="<UTC YYYY-MM-DD>"
# -D FIRMWARE_BUILD_DATE="<same date>"  replaces the hard-coded "3 Dec 2026"

Import("env")

import os
import subprocess
from datetime import datetime, timezone


def _git(args):
    try:
        proc = subprocess.run(
            ["git", *args],
            cwd=env.subst("$PROJECT_DIR"),
            capture_output=True,
            text=True,
            timeout=15,
            check=False,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    if proc.returncode != 0:
        return None
    return proc.stdout or ""


def build_id():
    raw = _git(["rev-parse", "--short=8", "HEAD"])
    sha = (raw or "").strip()
    if not sha or any(c not in "0123456789abcdef" for c in sha):
        return "unknown"
    status = _git(["status", "--porcelain", "--untracked-files=no"])
    if status is None:
        return sha
    if status.strip():
        return sha + "-dirty"
    return sha


def ota_seq():
    # Optional pinned sequence: variants/rak4631/ota_seq (one decimal number).
    # Used when a release must sit below an already-tagged later sequence.
    # The release workflow reads the same file for the manifest seq.
    try:
        with open(os.path.join(env.subst("$PROJECT_DIR"), "variants", "rak4631", "ota_seq")) as f:
            pinned = f.read().strip()
        if pinned.isdigit():
            return int(pinned)
    except OSError:
        pass
    raw = _git(["rev-list", "--count", "HEAD"])
    n = (raw or "").strip()
    if n.isdigit():
        return int(n)
    return 0


def build_date():
    return datetime.now(timezone.utc).strftime("%Y-%m-%d")


_bid = build_id()
_seq = ota_seq()
_date = build_date()
print("build_id: FORK_BUILD_ID=%s FW_OTA_SEQ=%s FORK_BUILD_DATE=%s" % (_bid, _seq, _date))
env.Append(CPPDEFINES=[
    ("FORK_BUILD_ID", '\\"%s\\"' % _bid),
    ("FW_OTA_SEQ", str(_seq)),
    ("FORK_BUILD_DATE", '\\"%s\\"' % _date),
    ("FIRMWARE_BUILD_DATE", '\\"%s\\"' % _date),
])
