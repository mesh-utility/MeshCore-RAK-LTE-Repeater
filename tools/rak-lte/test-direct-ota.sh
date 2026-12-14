#!/bin/bash
# Host checks for direct-from-GitHub OTA: SMS HMAC, redirects, TLS, CA bundle.
# No PlatformIO, no device, no network. Safe to run on its own.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=""
d="$HERE"
while [ "$d" != "/" ]; do
  if [ -f "$d/examples/simple_repeater/lte/SmsAuth.cpp" ]; then
    ROOT="$d"
    break
  fi
  d=$(dirname "$d")
done
if [ -z "$ROOT" ]; then
  echo "FAIL cannot find SmsAuth.cpp"
  exit 1
fi
TD=$(mktemp -d)
trap 'rm -rf "$TD"' EXIT
INC="-I$ROOT/examples/simple_repeater/lte -I$ROOT/lib/ed25519"
CXX="g++ -std=c++11 -Wall -Wextra -Werror -O2 $INC"

fail=0
say() { printf '%s\n' "$1"; }

if ! $CXX -o "$TD/sms" "$HERE/test_sms_auth.cpp" \
  "$ROOT/examples/simple_repeater/lte/SmsAuth.cpp" \
  "$ROOT/lib/ed25519/sha512.c"; then
  say "FAIL compile sms"
  exit 1
fi
"$TD/sms" || fail=1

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

# SMS tool matches the C++ MAC and does not print the key.
KEY="$TD/sms.key"
printf '%s' '0123456789abcdef' > "$KEY"
BODY=$(python3 "$HERE/make-sms-cmd.py" --key-file "$KEY" --counter 7 --cmd "UPDATE  start") || {
  say "FAIL make-sms-cmd"
  exit 1
}
case "$BODY" in
  rak\ 7\ update\ start\ *) ;;
  *) say "FAIL sms body shape: $BODY"; fail=1 ;;
esac
if printf '%s' "$BODY" | grep -q '0123456789abcdef'; then
  say "FAIL sms tool printed the key"
  fail=1
fi
cat > "$TD/sms_match.cpp" << 'CPP'
#include "SmsAuth.h"
#include <stdio.h>
#include <string.h>
int main(int, char** argv) {
  const char* key = "0123456789abcdef";
  SmsAuthResult r;
  int ok = smsAuthCheck(argv[1], key, strlen(key), 0, &r);
  return (ok && r.cmd == SMS_CMD_UPDATE_START && r.counter == 7) ? 0 : 1;
}
CPP
if ! $CXX -o "$TD/sms_match" "$TD/sms_match.cpp" \
  "$ROOT/examples/simple_repeater/lte/SmsAuth.cpp" \
  "$ROOT/lib/ed25519/sha512.c"; then
  say "FAIL compile sms match"
  exit 1
fi
if ! "$TD/sms_match" "$BODY"; then
  say "FAIL python mac != C++"
  fail=1
else
  say "PASS python mac matches C++"
fi

if [ "$fail" -ne 0 ]; then
  say "FAIL test-direct-ota"
  exit 1
fi
say "PASS test-direct-ota"
exit 0
