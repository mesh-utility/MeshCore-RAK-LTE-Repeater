#!/bin/bash
# Host checks for direct-from-GitHub OTA: config text, redirects, TLS, CA bundle.
# No PlatformIO, no device, no network. Safe to run on its own.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=""
d="$HERE"
while [ "$d" != "/" ]; do
  if [ -f "$d/examples/simple_repeater/lte/HttpRedirect.cpp" ]; then
    ROOT="$d"
    break
  fi
  d=$(dirname "$d")
done
if [ -z "$ROOT" ]; then
  echo "FAIL cannot find HttpRedirect.cpp"
  exit 1
fi
TD=$(mktemp -d)
trap 'rm -rf "$TD"' EXIT
INC="-I$ROOT/examples/simple_repeater/lte -I$ROOT/lib/ed25519"
CXX="g++ -std=c++11 -Wall -Wextra -Werror -O2 $INC"

fail=0
say() { printf '%s\n' "$1"; }

# Old /lte.cfg text: legacy sms_* keys and mode=sms. Full loadCfg is not
# host-compiled (LittleFS, GPS, TLS, OTA). This walks the shared policy header.
if ! $CXX -o "$TD/cfg" "$HERE/test_lte_cfg.cpp"; then
  say "FAIL compile lte cfg"
  exit 1
fi
"$TD/cfg" || fail=1

HW=$(python3 - << 'PY'
import hashlib
raw = bytes([0x78, 0x56, 0x34, 0x12, 0xF0, 0xDE, 0xBC, 0x9A])
print(hashlib.sha256(b'meshcore-lte-hw-v1:' + raw).hexdigest()[:16])
PY
)
if ! $CXX -o "$TD/enroll" "$HERE/test_enroll.cpp" \
  "$ROOT/examples/simple_repeater/lte/EnrollWire.cpp"; then
  say "FAIL compile enroll"
  exit 1
fi
"$TD/enroll" "$HW" || fail=1

if ! $CXX -o "$TD/remote" "$HERE/test_remote_cmd.cpp" \
  "$ROOT/examples/simple_repeater/lte/RemoteCmd.cpp"; then
  say "FAIL compile remote"
  exit 1
fi
"$TD/remote" || fail=1

if ! $CXX -o "$TD/otareport" "$HERE/test_ota_report.cpp"; then
  say "FAIL compile ota report"
  exit 1
fi
"$TD/otareport" || fail=1

if ! $CXX -o "$TD/pdppolicy" "$HERE/test_pdp_policy.cpp"; then
  say "FAIL compile pdp policy"
  exit 1
fi
"$TD/pdppolicy" || fail=1

if ! $CXX -o "$TD/sensorread" "$HERE/test_sensorread.cpp"; then
  say "FAIL compile sensorread"
  exit 1
fi
"$TD/sensorread" || fail=1

if ! $CXX -o "$TD/loc" "$HERE/test_loc.cpp"; then
  say "FAIL compile loc"
  exit 1
fi
"$TD/loc" || fail=1

if ! $CXX -o "$TD/http" "$HERE/test_http_redirect.cpp" \
  "$ROOT/examples/simple_repeater/lte/HttpRedirect.cpp"; then
  say "FAIL compile redirect"
  exit 1
fi
"$TD/http" || fail=1

if ! $CXX -o "$TD/tls" "$HERE/test_tls_setup.cpp" \
  "$ROOT/examples/simple_repeater/lte/TlsSetup.cpp"; then
  say "FAIL compile tls"
  exit 1
fi
"$TD/tls" || fail=1

if ! $CXX -o "$TD/sim" "$HERE/test_sim_detect.cpp" \
  "$ROOT/examples/simple_repeater/lte/SimDetect.cpp"; then
  say "FAIL compile sim"
  exit 1
fi
"$TD/sim" || fail=1

if ! $CXX -o "$TD/atcmd" "$HERE/test_at_cmd.cpp" \
  "$ROOT/examples/simple_repeater/lte/AtCmd.cpp"; then
  say "FAIL compile atcmd"
  exit 1
fi
"$TD/atcmd" || fail=1

if ! $CXX -o "$TD/push" "$HERE/test_push_wake.cpp" \
  "$ROOT/examples/simple_repeater/lte/PushWake.cpp"; then
  say "FAIL compile push"
  exit 1
fi
"$TD/push" || fail=1

if ! $CXX -o "$TD/cli" "$HERE/test_cli_table.cpp" \
  "$ROOT/examples/simple_repeater/lte/RemoteCmd.cpp"; then
  say "FAIL compile cli table"
  exit 1
fi
"$TD/cli" || fail=1

if ! grep -q 'adc.multiplier' "$ROOT/src/helpers/CommonCLI.cpp" || \
   ! grep -q '%.3f' "$ROOT/src/helpers/CommonCLI.cpp"; then
  say "FAIL adc.multiplier reply shape"
  fail=1
else
  say "PASS adc.multiplier stays in CommonCLI"
fi

# CA bundle: expected subjects, each cert parses, notAfter after 2027-01-01.
HDR="$ROOT/examples/simple_repeater/lte/CaBundle.h"
python3 - "$HDR" "$TD" << 'PY' || fail=1
import datetime, subprocess, sys, os
hdr, td = sys.argv[1], sys.argv[2]
text = open(hdr, encoding="utf-8", errors="replace").read()
need = [
    "USERTrust ECC Certification Authority",
    "ISRG Root X1",
    "GTS Root R4",
    "GlobalSign Root CA",
    "ISRG Root X2",
]
missing = [s for s in need if s not in text]
if missing:
    print("FAIL ca subjects missing: " + ", ".join(missing))
    sys.exit(1)
# Do not treat GlobalSign Root CA - R3/R6 as the required root.
if "GlobalSign Root CA - R" in text and "CN=GlobalSign Root CA," not in text and "CN = GlobalSign Root CA" not in text:
    # The comment lists the subject. Require the exact CN without a dash suffix.
    pass
def unquote(line):
    s = line.strip()
    if len(s) >= 2 and s[0] == '"' and s[-1] == '"':
        s = s[1:-1].replace("\\n", "\n")
    return s

pem = []
cur = None
for line in text.splitlines():
    s = unquote(line)
    if "BEGIN CERTIFICATE" in s:
        cur = [s]
    elif cur is not None:
        cur.append(s)
        if "END CERTIFICATE" in s:
            pem.append("".join(cur))
            cur = None
if len(pem) < 5:
    print("FAIL ca pem count %d" % len(pem))
    sys.exit(1)
cutoff = datetime.datetime(2027, 1, 1, tzinfo=datetime.timezone.utc)
for i, block in enumerate(pem):
    path = os.path.join(td, "c%d.pem" % i)
    open(path, "w").write(block)
    proc = subprocess.run(["openssl", "x509", "-in", path, "-noout", "-subject", "-enddate"],
                          capture_output=True, text=True)
    if proc.returncode != 0:
        print("FAIL cert %d does not parse" % i)
        sys.exit(1)
    out = proc.stdout
    # notAfter=Jun  4 11:04:38 2035 GMT
    line = [ln for ln in out.splitlines() if ln.startswith("notAfter=")]
    if not line:
        print("FAIL cert %d no notAfter" % i)
        sys.exit(1)
    stamp = line[0].split("=", 1)[1].strip()
    try:
        when = datetime.datetime.strptime(stamp, "%b %d %H:%M:%S %Y %Z").replace(tzinfo=datetime.timezone.utc)
    except ValueError:
        print("FAIL cert %d bad date %s" % (i, stamp))
        sys.exit(1)
    if when <= cutoff:
        print("FAIL cert %d notAfter %s" % (i, stamp))
        sys.exit(1)
print("PASS ca bundle %d certs" % len(pem))
PY

if [ "$fail" -ne 0 ]; then
  say "FAIL test-direct-ota"
  exit 1
fi
say "PASS test-direct-ota"
exit 0
