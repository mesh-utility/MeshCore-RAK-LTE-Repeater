#!/bin/bash
# Host check: BG77Modem PWRKEY sequencing (cold boot with the module off must be one pulse).
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
TD=$(mktemp -d)
trap 'rm -rf "$TD"' EXIT
g++ -std=c++11 -O2 -DLTE_CHECKIN=1 -I"$HERE/bg77-mock" -I"$ROOT/src" "$HERE/test_bg77_pwrkey.cpp" "$ROOT/src/helpers/nrf52/BG77Modem.cpp" -o "$TD/t"
"$TD/t"
