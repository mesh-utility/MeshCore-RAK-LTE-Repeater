#!/bin/bash
# Native TlsSock helper checks (DNS build/parse, HTTP status/complete/dechunk). No device, no network.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
TD=$(mktemp -d)
trap 'rm -rf "$TD"' EXIT
g++ -std=c++17 -O2 -Wall -I"$ROOT/examples/simple_repeater/lte" -o "$TD/t" "$HERE/test_tlssock.cpp" \
  "$ROOT/examples/simple_repeater/lte/TlsSock.cpp" || { echo "FAIL compile"; exit 1; }
"$TD/t"
# One DNS round under one 15 s deadline, pdpdeact abort (DnsLookup.h against a fake modem).
g++ -std=c++11 -O2 -Wall -Wextra -Werror -I"$ROOT/examples/simple_repeater/lte" -o "$TD/d" "$HERE/test_dns_lookup.cpp" || { echo "FAIL compile dns lookup"; exit 1; }
"$TD/d" || exit 1
