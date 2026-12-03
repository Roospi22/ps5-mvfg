#!/bin/bash
# Host test of the ME barrier rewrite in our inline blocks (native/m3b3/me_barrier.h). Needs gcc or clang.
#   bash native/m3b3/tests/run_me_barrier_test.sh
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CC=${CC:-cc}
B=$(mktemp -d); trap 'rm -rf "$B"' EXIT
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -o "$B/me_barrier_test" "$HERE/me_barrier_test.c"
"$B/me_barrier_test"
