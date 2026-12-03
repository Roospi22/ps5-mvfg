#!/bin/bash
# Host test of the inline loop's pacing arithmetic (native/m3b3/pacing_math.h): the cadence table and the vblank
# simulator. Needs gcc or clang.
#   bash native/m3b3/tests/run_pacing_test.sh
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CC=${CC:-cc}
B=$(mktemp -d); trap 'rm -rf "$B"' EXIT
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -o "$B/pacing_test" "$HERE/pacing_test.c"
"$B/pacing_test"
