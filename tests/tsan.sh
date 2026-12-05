#!/usr/bin/env bash
# Rebuild with ThreadSanitizer and run the transfer suite to check the
# sender's two threads for data races. ASLR is disabled because some
# kernels (e.g. WSL2) map memory where TSan does not expect it.
set -uo pipefail
cd "$(dirname "$0")/.."
make clean >/dev/null
make CC="gcc -fsanitize=thread" >/dev/null || exit 1
setarch "$(uname -m)" -R ./tests/run_transfers.sh > build/tsan.log 2>&1
status=$?
races=$(grep -c "WARNING: ThreadSanitizer" build/tsan.log || true)
grep -E "PASS|FAIL" build/tsan.log | cut -c1-26
echo "suite exit: $status, data races reported: $races"
cp build/tsan.log /tmp/rudp_tsan.log
make clean >/dev/null && make >/dev/null
[ "$status" -eq 0 ] && [ "$races" -eq 0 ]
