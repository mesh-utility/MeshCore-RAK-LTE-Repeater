# PlatformIO pre-script for the LTE repeater env.
# -D FORK_BUILD_ID="<git short sha>[-dirty]"  (or "unknown")

Import("env")

import subprocess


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


_bid = build_id()
print("build_id: FORK_BUILD_ID=%s" % _bid)
env.Append(CPPDEFINES=[("FORK_BUILD_ID", '\\"%s\\"' % _bid)])
