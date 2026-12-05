# Learn RUDP before the interview

Go through this in order. Each step takes 20–40 minutes. By the end you should be able to explain every line, because the interviewer **will** ask "walk me through this project".

## Day 1: the why (30 min)
1. **What's wrong with UDP?** Packets can be lost, duplicated, reordered or corrupted, and nothing fixes it. TCP fixes all four. RUDP rebuilds that on top of UDP.
2. **The 30-second pitch:**
   > "I built a reliable transport protocol over UDP in C. It has a handshake, CRC-32 checksums and a selective-repeat sliding window with per-packet ACKs. It uses adaptive retransmission timers from RFC 6298 and fast retransmit. The sender is multithreaded with pthreads: one thread sends, one processes ACKs, sharing state under a mutex and condition variable. I tested it with a loss simulator. Files arrive identical at 20% packet loss, and fast retransmit made lossy transfers about 20× faster."
3. Run it yourself in WSL: `cd /mnt/e/RUDP && make test`. Watch the PASS lines.

## Day 2: packets (`include/rudp.h`, `src/packet.c`)
- **Header**: seq, ack, flags, len, crc = 16 bytes. `#pragma pack` stops the compiler adding padding.
- **Network byte order**: `htonl`/`htons` convert to big-endian before sending, and `ntohl`/`ntohs` convert back. Different CPUs store numbers differently, so the wire needs one agreed format.
- **CRC-32**: a checksum. The sender computes it over the packet, and the receiver recomputes and compares. If they differ, the packet is corrupted and dropped. The table makes it fast (one lookup per byte).
- Q: *Why CRC and not just a sum?* A CRC catches every single-bit and burst error up to 32 bits. A plain sum misses swapped bytes.

## Day 3: the sliding window (`src/sender.c`, `src/receiver.c`)
- **Stop-and-wait** (window = 1): send one packet, wait for its ACK. It's slow because the link sits idle.
- **Sliding window**: keep `W` packets in flight. `base` is the oldest unacked packet and `next` is the next new one. When `base` is ACKed, the window slides.
- **Go-Back-N vs Selective Repeat**: GBN resends everything after a loss. SR (what this uses) resends only the lost packet, and the receiver buffers out-of-order packets.
- Slots are indexed `seq % W`, which makes the buffer circular.
- The receiver re-ACKs packets it already has (`seq < expected`), because its first ACK was probably lost.

## Day 4: timers (`rtt_sample` in sender.c)
- **RTT** = time from sending a packet to getting its ACK.
- **RFC 6298**: SRTT is a smoothed average, RTTVAR is how much it varies, and RTO = SRTT + 4·RTTVAR.
- **Karn's algorithm**: if a packet was retransmitted, you don't know which copy the ACK belongs to, so don't use it as an RTT sample.
- **Backoff**: after a timeout, double the RTO, because the network may be congested.

## Day 5: fast retransmit
- Waiting for a timer is slow. If 3 packets sent *after* packet k have been ACKed, k is almost certainly lost, so resend it now.
- **The bug I hit and fixed:** first I counted *any* later ACK. A freshly resent packet would then be resent again before its own ACK could come back. That caused 4,676 retransmits for about 250 losses. The fix was to count only packets sent *after* the missing one's latest send. Now retransmits match actual losses. **This is a great story for "tell me about a bug you fixed".**

## Day 6: threads (`ack_thread`, the main loop)
- **Two threads, one shared window.** Every read and write of the window happens while holding `S.mu` (a mutex).
- **Condition variable**: the main thread sleeps in `pthread_cond_timedwait` and the ACK thread signals it when the window slides. That's better than spinning, which wastes CPU.
- **Shutdown**: the ACK thread's `recv` has a 50 ms timeout, so it regularly re-checks the `done` flag and exits cleanly.
- **ThreadSanitizer** (`tests/tsan.sh`) instruments every memory access and reported 0 data races.

## Likely interview questions
| Question | Answer |
|---|---|
| Why not just use TCP? | To learn and control the mechanics. Real examples of reliability built on UDP: QUIC (HTTP/3), TFTP, game netcode. |
| What happens if the SYN-ACK is lost? | The sender retries SYN (up to 30 times). The receiver answers duplicate SYNs again. |
| What if the last ACK / FIN-ACK is lost? | The receiver lingers 500 ms after FIN and re-answers repeated FINs. TCP's TIME_WAIT does the same job. |
| What does your protocol NOT do? | Congestion control (fixed window). Next would be AIMD like TCP Reno. |
| How would you make it faster? | Congestion-controlled window, larger packets near the MTU, `sendmmsg` batching, zero-copy. |
| What is the MTU and why 1024 bytes? | Ethernet MTU is 1500 bytes. A 1024-byte payload plus a 16-byte header plus 28 bytes of UDP/IP headers fits without IP fragmentation. |
| Mutex vs spinlock? | A mutex sleeps while waiting. A spinlock busy-waits, which is only worth it for very short critical sections. |
| Process vs thread? | Threads share memory (that's why we need the mutex). Processes don't. |
