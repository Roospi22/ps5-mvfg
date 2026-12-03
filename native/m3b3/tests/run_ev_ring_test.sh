#!/bin/bash
# Host test of the event trace's ring (native/m3b3/ev_ring.h): 3 producer threads, 1 consumer. Needs gcc or clang.
#   bash native/m3b3/tests/run_ev_ring_test.sh
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CC=${CC:-cc}
B=$(mktemp -d); trap 'rm -rf "$B"' EXIT
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -pthread -o "$B/ev_ring_test" \
  "$HERE/ev_ring_test.c"
"$B/ev_ring_test"
# the same under the thread sanitizer (the ring's atomics), where the compiler has it
if "$CC" -std=c11 -O1 -g -fsanitize=thread -pthread -o "$B/ev_ring_tsan" "$HERE/ev_ring_test.c" 2>/dev/null; then
  TSAN_OPTIONS=halt_on_error=1 "$B/ev_ring_tsan" > /dev/null && echo "thread sanitizer: clean"
fi
