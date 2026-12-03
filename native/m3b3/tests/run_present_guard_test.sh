#!/bin/bash
# Host model test of the output-set forfeit (native/m3b3/present_guard.h): worker, "GPU" and present threads with
# injected present stalls - no flipped generated frame is mixed. Needs gcc or clang.
#   bash native/m3b3/tests/run_present_guard_test.sh
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CC=${CC:-cc}
B=$(mktemp -d); trap 'rm -rf "$B"' EXIT
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -pthread -o "$B/present_guard_test" \
  "$HERE/present_guard_test.c"
"$B/present_guard_test"
