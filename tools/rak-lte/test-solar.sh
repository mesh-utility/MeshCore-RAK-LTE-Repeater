#!/bin/bash
# Native SolarState checks. No PlatformIO, no device, no network.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=""
d="$HERE"
while [ "$d" != "/" ]; do
  if [ -f "$d/examples/simple_repeater/lte/SolarState.cpp" ]; then
    ROOT="$d"
    break
  fi
  d=$(dirname "$d")
done
if [ -z "$ROOT" ] && [ -f "$HERE/../mc119/examples/simple_repeater/lte/SolarState.cpp" ]; then
  ROOT=$(cd "$HERE/../mc119" && pwd)
fi
if [ -z "$ROOT" ]; then
  echo "FAIL cannot find SolarState.cpp"
  exit 1
fi
TD=$(mktemp -d)
trap 'rm -rf "$TD"' EXIT
g++ -std=c++17 -O2 -Wall -Wextra \
  -I"$ROOT/examples/simple_repeater/lte" \
  -o "$TD/test_solar" \
  "$HERE/test_solar.cpp" \
  "$ROOT/examples/simple_repeater/lte/SolarState.cpp" || {
  echo "FAIL compile"
  exit 1
}
if ! "$TD/test_solar"; then
  echo "FAIL test-solar"
  exit 1
fi
echo "PASS test-solar.sh"
exit 0
