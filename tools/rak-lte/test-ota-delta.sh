#!/bin/bash
# Native binary delta OTA tests (generator, C applier, signed delta manifest).
# No PlatformIO, no device, no network, never touches real signing keys.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
TD=$(mktemp -d)
trap 'rm -rf "$TD"' EXIT

echo "=== 1. Generate & Python-verify RKD1 patches ==="
B6="/workspace/rak-lte-repeater/release-files/beta6-fe463982/publish/RAK4631_repeater_lte-1.0.0-beta.6-fe463982.bin"
B7="/workspace/rak-lte-repeater/release-files/beta7-1f24ec4a/publish/RAK4631_repeater_lte-1.0.0-beta.7-1f24ec4a.bin"
B5="/workspace/rak-lte-repeater/release-files/beta5-91ca1d05/publish/RAK4631_repeater_lte-1.0.0-beta.5-91ca1d05.bin"
B4="/workspace/rak-lte-repeater/release-files/beta4-1ec5c5ef/RAK4631_repeater_lte-1.0.0-beta.4-1ec5c5ef.bin"

PAIRS=()
if [ -f "$B6" ] && [ -f "$B7" ]; then
  echo "-- beta.6 -> beta.7 --"
  python3 "$HERE/make-ota-delta.py" "$B6" "$B7" -o "$TD/b6_b7.delta"
  PAIRS+=("$B6" "$B7" "$TD/b6_b7.delta")
fi
if [ -f "$B5" ] && [ -f "$B6" ]; then
  echo "-- beta.5 -> beta.6 --"
  python3 "$HERE/make-ota-delta.py" "$B5" "$B6" -o "$TD/b5_b6.delta"
  PAIRS+=("$B5" "$B6" "$TD/b5_b6.delta")
fi
if [ -f "$B4" ] && [ -f "$B5" ]; then
  echo "-- beta.4 -> beta.5 --"
  python3 "$HERE/make-ota-delta.py" "$B4" "$B5" -o "$TD/b4_b5.delta"
  PAIRS+=("$B4" "$B5" "$TD/b4_b5.delta")
fi

echo "=== 2. Compile & run C11 host test suite on exact firmware OtaDelta.c ==="
gcc -std=c11 -O2 -Wall -Wextra -Werror \
  -I"$ROOT/examples/simple_repeater/lte" \
  -o "$TD/test_ota_delta" \
  "$HERE/test_ota_delta.c" \
  "$ROOT/examples/simple_repeater/lte/OtaDelta.c"
"$TD/test_ota_delta" "${PAIRS[@]}"

echo "=== 3. Signed delta manifest & backward-compatibility checks (temp keypair) ==="
python3 "$HERE/ota-keygen.py" --out "$TD/tmp" >/dev/null
if [ -f "$B6" ] && [ -f "$B7" ]; then
  python3 "$HERE/make-ota-manifest.py" "$B7" \
    --version 1.0.0-beta.7 --build 1f24ec4a --seq 3949 \
    --url https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/v1.0.0-beta.7/RAK4631_repeater_lte-1.0.0-beta.7-1f24ec4a.bin \
    --key "$TD/tmp.key" -o "$TD/plain.manifest" 2>/dev/null
  python3 "$HERE/make-ota-manifest.py" "$TD/plain.manifest" --verify "$TD/tmp.pub" >/dev/null
  echo "PASS plain manifest verify"

  python3 "$HERE/make-ota-manifest.py" "$B7" \
    --version 1.0.0-beta.7 --build 1f24ec4a --seq 3949 \
    --url https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/v1.0.0-beta.7/RAK4631_repeater_lte-1.0.0-beta.7-1f24ec4a.bin \
    --delta "$TD/b6_b7.delta" --delta-from "$B6" \
    --delta-url https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/v1.0.0-beta.7/RAK4631_repeater_lte-1.0.0-beta.6-to-beta.7.delta \
    --key "$TD/tmp.key" -o "$TD/delta.manifest" 2>/dev/null
  SZ=$(wc -c < "$TD/delta.manifest")
  if [ "$SZ" -ge 1025 ]; then
    echo "FAIL delta manifest $SZ bytes >= 1025"
    exit 1
  fi
  echo "PASS delta manifest size ($SZ bytes < 1025)"
  python3 "$HERE/make-ota-manifest.py" "$TD/delta.manifest" --verify "$TD/tmp.pub" >/dev/null
  echo "PASS delta manifest verify"

  grep -v '^delta_' "$TD/delta.manifest" > "$TD/stripped.manifest"
  python3 "$HERE/make-ota-manifest.py" "$TD/stripped.manifest" --verify "$TD/tmp.pub" >/dev/null
  echo "PASS stripped delta lines still verify (beta.5-beta.7 compat)"

  sed 's/beta.7.delta/beta.7.bad.delta/' "$TD/delta.manifest" > "$TD/tampered_url.manifest"
  if python3 "$HERE/make-ota-manifest.py" "$TD/tampered_url.manifest" --verify "$TD/tmp.pub" >/dev/null 2>&1; then
    echo "FAIL tampered delta_url passed"; exit 1
  fi
  echo "PASS tampered delta_url rejected"

  grep -v '^delta_sig=' "$TD/delta.manifest" > "$TD/nosig.manifest"
  if python3 "$HERE/make-ota-manifest.py" "$TD/nosig.manifest" --verify "$TD/tmp.pub" >/dev/null 2>&1; then
    echo "FAIL missing delta_sig passed"; exit 1
  fi
  echo "PASS missing delta_sig rejected"
fi

echo "=== ALL DELTA OTA TESTS PASSED ==="
