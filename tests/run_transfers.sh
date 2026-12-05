#!/usr/bin/env bash
# End-to-end tests: send a random file over loopback under different
# simulated network conditions and check the copy is byte-identical.
set -euo pipefail
cd "$(dirname "$0")/.."

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
head -c 5000000 /dev/urandom > "$TMP/in.bin"
WANT=$(sha256sum "$TMP/in.bin" | cut -d' ' -f1)

# name            loss  corrupt  window
CASES=(
  "clean           0     0        64"
  "loss-5%         0.05  0        64"
  "loss-20%        0.20  0        64"
  "corrupt-2%      0     0.02     64"
  "loss10+corrupt2 0.10  0.02     32"
  "stop-and-wait   0.05  0        1"
)

port=9100
fail=0
printf "%-16s %-8s %s\n" "case" "result" "sender stats"
for c in "${CASES[@]}"; do
  read -r name loss corrupt win <<<"$c"
  port=$((port + 1))
  rm -f "$TMP/out.bin"
  # The stop-and-wait case uses a smaller file so it finishes quickly.
  src="$TMP/in.bin"; want="$WANT"
  if [ "$win" = 1 ]; then
    head -c 300000 "$TMP/in.bin" > "$TMP/small.bin"; src="$TMP/small.bin"
    want=$(sha256sum "$src" | cut -d' ' -f1)
  fi
  ./bin/rudp_recv "$port" "$TMP/out.bin" -l "$loss" -c "$corrupt" -s 7 > "$TMP/recv.log" &
  rpid=$!
  sleep 0.2
  stats=$(timeout 120 ./bin/rudp_send 127.0.0.1 "$port" "$src" -w "$win" -l "$loss" -c "$corrupt" -s 3 | tr '\n' ' ')
  wait "$rpid"
  got=$(sha256sum "$TMP/out.bin" | cut -d' ' -f1)
  if [ "$got" = "$want" ]; then res="PASS"; else res="FAIL"; fail=1; fi
  printf "%-16s %-8s %s\n" "$name" "$res" "$stats"
done
exit $fail
