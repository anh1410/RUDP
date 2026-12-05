# RUDP: reliable file transfer over UDP, in C

UDP drops, duplicates, reorders and corrupts packets. RUDP is a small transport protocol on top of it that delivers a file **byte-for-byte**, using the same ideas TCP uses: a handshake, sequence numbers, checksums, a sliding window, ACKs, adaptive retransmission timers and fast retransmit.

Written in C11 for Linux with POSIX sockets and pthreads. There are no dependencies.

## Results (5 MB file over loopback, simulated bad link)

| Network condition | Result | Throughput | Retransmits |
|---|---|---|---|
| clean | ✅ identical (SHA-256) | ~35 MB/s | 0 |
| 5% loss | ✅ | ~30 MB/s | 543 (all fast) |
| 20% loss | ✅ | ~3.3 MB/s | 2,730 |
| 2% corruption | ✅ | ~30 MB/s | 196 |
| 10% loss + 2% corruption | ✅ | ~6.8 MB/s | 1,398 |
| stop-and-wait (window 1), 5% loss | ✅ | ~0.33 MB/s | 28 |

Loss is applied **in both directions**, to data and to ACKs. Fast retransmit made the lossy cases **18–20× faster** than timeout-only recovery (5% loss: 1.67 → 29.7 MB/s).

## Design

```
 sender                                        receiver
 ------                                        --------
 SYN (file size, window)  ─────────────────▶   open file
                          ◀─────────────────   SYN|ACK
 DATA 1..W  (window full) ─────────────────▶   buffer in-order / out-of-order
                          ◀─────────────────   ACK n   (one per packet)
 slide window, send more  ─────────────────▶   write in sequence order
 ...
 FIN                      ─────────────────▶
                          ◀─────────────────   FIN|ACK  (then lingers 500 ms)
```

**Packet header** (16 bytes, network byte order): `seq | ack | flags | len | crc32`, then up to 1024 payload bytes. CRC-32 (IEEE 802.3) covers the header and the payload, so any corrupted packet is dropped and treated as lost.

**Selective repeat.** The sender keeps up to `W` unacknowledged packets in flight (`W` = 1–256). The receiver ACKs each packet individually and buffers out-of-order packets, so only the packets that were actually lost get resent.

**Two sender threads** share the window under one mutex and condition variable:
- **Main thread**: fills the window and retransmits packets whose timer expired.
- **ACK thread**: receives ACKs, marks slots done, samples RTT, slides the window and wakes the main thread.

**Adaptive timeout (RFC 6298).** RTO = SRTT + 4·RTTVAR, clamped to 20 ms–3 s.
- *Karn's algorithm*: never take an RTT sample from a retransmitted packet, because you can't tell which copy was ACKed.
- *Exponential backoff*: RTO doubles after a timeout.

**Fast retransmit.** Once 3 packets sent *after* packet `k` have been ACKed, `k` is resent immediately instead of waiting for its timer. Only later-sent packets count, so a fresh retransmission isn't resent again before its own ACK can arrive. This is the idea behind TCP's duplicate-ACK and RACK loss detection.

**Lossy channel simulator.** `-l` (loss) and `-c` (corruption) drop or bit-flip packets on send. That makes the protocol testable on one machine as if it were running over a bad wireless link.

## Build and run (Linux / WSL)

```bash
make                      # builds bin/rudp_send, bin/rudp_recv, bin/test_packet
make test                 # unit tests + end-to-end transfer suite

./bin/rudp_recv 9000 out.bin                       # terminal 1
./bin/rudp_send 127.0.0.1 9000 in.bin -w 64        # terminal 2

# simulate a bad link on both ends
./bin/rudp_recv 9000 out.bin -l 0.1 -c 0.02
./bin/rudp_send 127.0.0.1 9000 in.bin -w 32 -l 0.1 -c 0.02
```

## Testing

- `tests/test_packet.c`: checks the CRC-32 against the IEEE check value (`0xCBF43926`), header and payload round-trips, that **all 240 single-bit flips** in a packet are detected, and that truncated, runt and oversized packets are rejected.
- `tests/run_transfers.sh`: transfers a random file under 6 network conditions and compares SHA-256 hashes.
- `tests/tsan.sh`: rebuilds with **ThreadSanitizer** and reruns the suite. It reports 0 data races.
- Builds cleanly with `-Wall -Wextra -Wpedantic -Werror`.

## Layout

```
include/rudp.h     packet format, flags, shared API
src/packet.c       CRC-32, pkt_seal (host→wire), pkt_open (validate, wire→host)
src/net.c          lossy sendto, monotonic clock, socket timeouts
src/sender.c       handshake, sliding window, RTO, fast retransmit, ACK thread
src/receiver.c     receive window, reordering buffer, in-order delivery, FIN linger
tests/             unit tests, transfer suite, ThreadSanitizer run
```

## Limitations and next steps

- No congestion control yet; the window is fixed. Next would be TCP Reno-style AIMD (slow start, then additive increase / multiplicative decrease).
- One transfer per receiver process.
- 32-bit sequence numbers with no wrap-around handling, so files are limited to about 4 TB.
