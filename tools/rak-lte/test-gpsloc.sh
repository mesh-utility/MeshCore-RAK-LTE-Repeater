#!/bin/bash
# Native GpsLoc checks. No PlatformIO, no device, no network.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=""
d="$HERE"
while [ "$d" != "/" ]; do
  if [ -f "$d/examples/simple_repeater/lte/GpsLoc.cpp" ]; then
    ROOT="$d"
    break
  fi
  d=$(dirname "$d")
done
if [ -z "$ROOT" ] && [ -f "$HERE/../mc119/examples/simple_repeater/lte/GpsLoc.cpp" ]; then
  ROOT=$(cd "$HERE/../mc119" && pwd)
fi
if [ -z "$ROOT" ]; then
  echo "FAIL cannot find GpsLoc.cpp"
  exit 1
fi
TD=$(mktemp -d)
trap 'rm -rf "$TD"' EXIT

g++ -std=c++17 -O2 -Wall \
  -I"$ROOT/examples/simple_repeater/lte" \
  -o "$TD/test_gpsloc" \
  "$HERE/test_gpsloc.cpp" \
  "$ROOT/examples/simple_repeater/lte/GpsLoc.cpp" -lm || {
  echo "FAIL compile"
  exit 1
}

if ! "$TD/test_gpsloc"; then
  echo "FAIL test-gpsloc"
  exit 1
fi

g++ -std=c++17 -O2 -Wall -Wextra -Werror \
  -I"$ROOT/examples/simple_repeater/lte" \
  -o "$TD/test_ltetelem" \
  "$HERE/test_ltetelem.cpp" || {
  echo "FAIL compile ltetelem"
  exit 1
}

if ! "$TD/test_ltetelem"; then
  echo "FAIL test-ltetelem"
  exit 1
fi
g++ -std=c++17 -O2 -Wall -Wextra -Werror \
  -I"$ROOT/examples/simple_repeater/lte" \
  -o "$TD/test_clocksync" \
  "$HERE/test_clocksync.cpp" \
  "$ROOT/examples/simple_repeater/lte/ClockSync.cpp" || {
  echo "FAIL compile clocksync"
  exit 1
}
if ! "$TD/test_clocksync"; then
  echo "FAIL test-clocksync"
  exit 1
fi

g++ -std=c++17 -O2 -Wall -Wextra -Werror \
  -I"$ROOT/examples/simple_repeater/lte" \
  -o "$TD/test_modem_policy" \
  "$HERE/test_modem_policy.cpp" || {
  echo "FAIL compile modem_policy"
  exit 1
}
if ! "$TD/test_modem_policy"; then
  echo "FAIL test-modem-policy"
  exit 1
fi

g++ -std=c++17 -O2 -Wall -Wextra -Werror \
  -DFORK_POWER_SAVING=1 -DFORK_MODEM_LIGHT_SLEEP=1 \
  -I"$ROOT/examples/simple_repeater/lte" \
  -o "$TD/test_modem_policy_on" \
  "$HERE/test_modem_policy.cpp" || {
  echo "FAIL compile modem_policy flags"
  exit 1
}
if ! "$TD/test_modem_policy_on"; then
  echo "FAIL test-modem-policy flags"
  exit 1
fi
if ! bash "$HERE/test-direct-ota.sh"; then
  echo "FAIL test-direct-ota"
  exit 1
fi
echo "PASS test-gpsloc.sh"
exit 0
