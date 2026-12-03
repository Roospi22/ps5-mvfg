#!/bin/bash
# Host test of the inline loop's pad -> screen latency probe (native/m3b3/latency_probe.h): first reads, stamps, the
# closing of real flips and the percentile. Needs gcc or clang.
#   bash native/m3b3/tests/run_latency_probe_test.sh
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CC=${CC:-cc}
B=$(mktemp -d); trap 'rm -rf "$B"' EXIT
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -o "$B/latency_probe_test" "$HERE/latency_probe_test.c"
"$B/latency_probe_test"
