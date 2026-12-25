#!/bin/bash
# Host tests for multi-delta OTA manifests. Throwaway dev key in a temp dir; never touches release keys.
# Uses the published v1.0.0, v1.0.1-beta.2 and v1.0.1 images downloaded into a work dir, or builds
# deltas between the local copies passed as BASE_100, BASE_B2, TARGET.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
B100="${1:?v1.0.0 .bin}"
BB2="${2:?v1.0.1-beta.2 .bin}"
TGT="${3:?target .bin}"
TD=$(mktemp -d)
trap 'rm -rf "$TD"' EXIT
python3 "$HERE/ota-keygen.py" --out "$TD/dev" >/dev/null
python3 "$HERE/make-ota-delta.py" "$B100" "$TGT" -o "$TD/d100.delta" >/dev/null
python3 "$HERE/make-ota-delta.py" "$BB2" "$TGT" -o "$TD/db2.delta" >/dev/null
URL=https://github.com/mesh-utility/MeshCore-RAK-LTE-Repeater/releases/download/v1.0.1
# Stable-channel layout: legacy block aimed at v1.0.0, d2 for beta.2.
python3 "$HERE/make-ota-manifest.py" "$TGT" --version 1.0.1 --build 1b35b6ed --seq 3955 \
  --url "$URL/RAK4631_repeater_lte-1.0.1.bin" \
  --delta "$TD/d100.delta" --delta-from "$B100" --delta-url "$URL/RAK4631_repeater_lte-1.0.0-to-1.0.1.delta" \
  --extra-delta "$TD/db2.delta,$BB2,RAK4631_repeater_lte-1.0.1-beta.2-to-1.0.1.delta" \
  --v2-out "$TD/rak-lte.v2.manifest" --key "$TD/dev.key" -o "$TD/rak-lte.manifest" >/dev/null 2>"$TD/gen.err" || { cat "$TD/gen.err"; exit 1; }
python3 "$HERE/make-ota-manifest.py" "$TD/rak-lte.manifest" --verify "$TD/dev.pub" >/dev/null
echo "PASS legacy manifest verifies ($(wc -c < "$TD/rak-lte.manifest") bytes)"
python3 "$HERE/make-ota-manifest.py" "$TD/rak-lte.v2.manifest" --verify "$TD/dev.pub" >/dev/null
echo "PASS v2 manifest verifies ($(wc -c < "$TD/rak-lte.v2.manifest") bytes)"
g++ -std=c++17 -O2 -Wall -I"$ROOT/lib/ed25519" -I"$ROOT/examples/simple_repeater/lte" -o "$TD/t" \
  "$HERE/test_ota_multidelta.cpp" "$ROOT/examples/simple_repeater/lte/OtaManifest.cpp" "$ROOT"/lib/ed25519/*.c
"$TD/t" "$TD/rak-lte.v2.manifest" "$TD/rak-lte.manifest" "$TD/dev.pub" \
  "$(sha256sum "$B100" | cut -c1-64)" "$(sha256sum "$BB2" | cut -c1-64)" "$(sha256sum "$TGT" | cut -c1-64)"
# Legacy parser simulation (v1.0.0 sources; beta.2 parser is identical).
mkdir -p "$TD/legacy"
git -C "$ROOT" show v1.0.0:examples/simple_repeater/lte/OtaManifest.cpp > "$TD/legacy/OtaManifest.cpp"
git -C "$ROOT" show v1.0.0:examples/simple_repeater/lte/OtaManifest.h > "$TD/legacy/OtaManifest.h"
cat > "$TD/legacy/sim.cpp" <<'SIM'
#include "OtaManifest.h"
#include <stdio.h>
#include <string.h>
static char buf[8192];
int main(int argc, char** argv) {
  FILE* f = fopen(argv[1], "rb");
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  buf[n] = 0;
  if (n >= 1025) { printf("LEGACY REJECT size %zu >= 1025\n", n); return 1; }
  OtaManifest m; const char* why = nullptr;
  if (!otaManifestParse(buf, n, &m, &why)) { printf("LEGACY REJECT parse\n"); return 1; }
  uint8_t pub[32]; char hex[80];
  FILE* p = fopen(argv[2], "r");
  if (fscanf(p, "%64s", hex) != 1) return 2;
  fclose(p);
  otaHexToBytes(hex, pub, 32);
  bool sig = otaManifestVerify(&m, pub);
  bool dsig = m.have_delta && otaManifestDeltaVerify(&m, pub);
  printf("LEGACY ACCEPT size=%zu version=%s sig=%s delta_sig=%s\n", n, m.version, sig ? "ok" : "BAD", dsig ? "ok" : "BAD");
  return (sig && dsig) ? 0 : 1;
}
SIM
g++ -std=c++17 -O2 -I"$TD/legacy" -I"$ROOT/lib/ed25519" -o "$TD/legacy/sim" "$TD/legacy/sim.cpp" "$TD/legacy/OtaManifest.cpp" "$ROOT"/lib/ed25519/*.c
if "$TD/legacy/sim" "$TD/rak-lte.manifest" "$TD/dev.pub" | grep -q 'LEGACY ACCEPT'; then
  echo "PASS legacy v1.0.0 parser accepts the legacy manifest"
else
  echo "FAIL legacy parser rejected the legacy manifest"; exit 1
fi
if "$TD/legacy/sim" "$TD/rak-lte.v2.manifest" "$TD/dev.pub" | grep -q 'LEGACY REJECT size'; then
  echo "NOTE v2 manifest is over the legacy 1025-byte cap, which is why legacy units must keep fetching rak-lte.manifest"
fi
