# RUDP

A reliable file transfer protocol I built on top of UDP, in C.

UDP doesn't care if packets get lost, duplicated or corrupted. I wanted to understand how TCP actually deals with that, so I tried building the main pieces myself.

**Try the interactive simulator:** https://anh1410.github.io/RUDP/ (watch packets get lost and recovered, or drop them yourself)

## What it does

- Handshake, sequence numbers and ACKs
- CRC-32 checksum on every packet, so corrupted ones get dropped
- Selective-repeat sliding window (only lost packets are resent)
- Adaptive retransmission timeout (RFC 6298 + Karn's algorithm)
- Fast retransmit, so it doesn't just sit and wait for a timer
- Sender runs on two threads (pthreads): one sends, one handles ACKs

There's also a flag to simulate packet loss and corruption, so I could test it on one machine.

## Results

5 MB file over localhost:

| Condition | Throughput |
|---|---|
| no loss | ~35 MB/s |
| 5% loss | ~30 MB/s |
| 20% loss | ~3.3 MB/s |
| 10% loss + 2% corruption | ~6.8 MB/s |

The file arrived identical every time (checked with SHA-256). Adding fast retransmit made the lossy cases about 20x faster.

## Run it (Linux / WSL)

```bash
make
make test

./bin/rudp_recv 9000 out.bin                  # terminal 1
./bin/rudp_send 127.0.0.1 9000 in.bin -w 64   # terminal 2

# with 10% loss and 2% corruption
./bin/rudp_send 127.0.0.1 9000 in.bin -l 0.1 -c 0.02
```

## Things I'd add next

- Congestion control (right now the window size is fixed)
- Handling more than one transfer at a time
