#!/bin/bash
# Native ed25519 manifest checks. No PlatformIO, no device, no network.
# A throwaway keypair lives in a mktemp directory and is deleted on exit.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
# Sources live in the mc119 tree. This script also runs from the flat tools/ mirror.
ROOT=""
d="$HERE"
while [ "$d" != "/" ]; do
  if [ -f "$d/lib/ed25519/ed_25519.h" ] && [ -f "$d/examples/simple_repeater/lte/OtaManifest.cpp" ]; then
    ROOT="$d"
    break
  fi
  d=$(dirname "$d")
done
if [ -z "$ROOT" ] && [ -f "$HERE/../mc119/lib/ed25519/ed_25519.h" ]; then
  ROOT=$(cd "$HERE/../mc119" && pwd)
fi
if [ -z "$ROOT" ]; then
  echo "FAIL cannot find mc119 sources"
  exit 1
fi
TD=$(mktemp -d)
trap 'rm -rf "$TD"' EXIT

fail=0
say() { printf '%s\n' "$1"; }

if ! python3 "$HERE/ota_ed25519.py" --selftest; then
  say "FAIL python selftest"
  fail=1
else
  say "PASS python selftest"
fi

python3 "$HERE/ota-keygen.py" --out "$TD/ota" >"$TD/keygen.out" || {
  say "FAIL keygen"
  exit 1
}
# keygen stdout is the public key and the two paths. Do not print the seed file.
pub=$(head -n 1 "$TD/keygen.out")
if [ ! -s "$TD/ota.key" ] || [ ! -s "$TD/ota.pub" ]; then
  say "FAIL key files missing"
  exit 1
fi
mode=$(stat -c '%a' "$TD/ota.key")
if [ "$mode" != "600" ]; then
  say "FAIL seed mode $mode"
  fail=1
else
  say "PASS seed mode 0600"
fi

python3 - << PY
import struct
blob = bytearray(8192)
struct.pack_into("<II", blob, 0, 0x20010000, 0x26101)
open("$TD/fw.bin", "wb").write(blob)
PY

python3 "$HERE/make-ota-manifest.py" "$TD/fw.bin" \
  --version 1.2.3 --build abcdef01 \
  --url https://example.com/fw.bin \
  --board RAK_4631_repeater_lte \
  --key "$TD/ota.key" \
  -o "$TD/m.txt" || { say "FAIL manifest"; exit 1; }

if ! python3 "$HERE/make-ota-manifest.py" "$TD/m.txt" --verify "$TD/ota.pub" >"$TD/pyver.out"; then
  say "FAIL python verify"
  fail=1
else
  say "PASS python verify"
fi

g++ -std=c++17 -O2 \
  -I"$ROOT/lib/ed25519" \
  -I"$ROOT/examples/simple_repeater/lte" \
  -o "$TD/test_ota" \
  "$HERE/test_ota_manifest.cpp" \
  "$ROOT/examples/simple_repeater/lte/OtaManifest.cpp" \
  "$ROOT"/lib/ed25519/*.c || { say "FAIL compile"; exit 1; }

if ! "$TD/test_ota" "$TD/m.txt" "$TD/ota.pub"; then
  fail=1
fi

# Unsigned manifest still has no sig line.
python3 "$HERE/make-ota-manifest.py" "$TD/fw.bin" \
  --version 1.2.3 --build abcdef01 \
  --url https://example.com/fw.bin \
  -o "$TD/unsigned.txt" || { say "FAIL unsigned"; exit 1; }
if grep -q '^sig=' "$TD/unsigned.txt"; then
  say "FAIL unsigned has sig"
  fail=1
else
  say "PASS unsigned has no sig"
fi

if [ "$fail" -ne 0 ]; then
  say "FAIL test-ota-sign"
  exit 1
fi
say "PASS test-ota-sign"
exit 0
