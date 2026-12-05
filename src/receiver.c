/*
 * receiver.c - receives a file sent by rudp_send.
 *
 * Every valid DATA packet inside the receive window is ACKed individually
 * (selective repeat). Out-of-order packets are buffered and written to disk
 * in sequence order once the gap before them is filled. Packets below the
 * window are re-ACKed, because their earlier ACK was probably lost.
 */
#include <arpa/inet.h>
#include <getopt.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "rudp.h"

static int fd;
static struct sockaddr_in peer;

static void reply(uint16_t flags, uint32_t ack)
{
    rudp_pkt p = { 0 };
    p.h.ack = ack;
    p.h.flags = flags;
    size_t n = pkt_seal(&p);
    lossy_sendto(fd, &p, n, (struct sockaddr *)&peer, sizeof peer);
}

static int same_peer(const struct sockaddr_in *a)
{
    return a->sin_addr.s_addr == peer.sin_addr.s_addr && a->sin_port == peer.sin_port;
}

int main(int argc, char **argv)
{
    double loss = 0, corrupt = 0;
    unsigned seed = 2;
    int opt;
    while ((opt = getopt(argc, argv, "l:c:s:")) != -1) {
        switch (opt) {
        case 'l': loss = atof(optarg); break;
        case 'c': corrupt = atof(optarg); break;
        case 's': seed = (unsigned)atoi(optarg); break;
        default: goto usage;
        }
    }
    if (argc - optind != 2) {
usage:
        fprintf(stderr, "usage: %s <port> <outfile> [-l loss] [-c corrupt] [-s seed]\n", argv[0]);
        return 2;
    }
    int port = atoi(argv[optind]);
    const char *path = argv[optind + 1];
    sim_init(loss, corrupt, seed);

    if ((fd = socket(AF_INET, SOCK_DGRAM, 0)) < 0) {
        perror("socket");
        return 1;
    }
    int big = 4 << 20; /* a large socket buffer avoids kernel drops under bursts */
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);

    struct sockaddr_in me = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                              .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (bind(fd, (struct sockaddr *)&me, sizeof me) < 0) {
        perror("bind");
        return 1;
    }

    static rudp_pkt buf[RUDP_MAX_WINDOW];
    static int      have[RUDP_MAX_WINDOW];

    FILE    *out = NULL;
    int      connected = 0;
    uint64_t file_size = 0;
    uint32_t npkts = 0, window = 1, expected = 1;
    uint64_t received = 0, dups = 0, corrupted = 0, reordered = 0;
    double   start = 0, fin_deadline = 0;

    set_recv_timeout(fd, 1000);
    for (;;) {
        if (fin_deadline && now_ms() > fin_deadline)
            break;

        rudp_pkt p;
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t n = recvfrom(fd, &p, sizeof p, 0, (struct sockaddr *)&from, &fl);
        if (n < 0)
            continue;
        if (pkt_open(&p, (size_t)n) != 0) {
            corrupted++;
            continue;
        }

        if (p.h.flags & F_SYN) {
            if (!connected) {
                if (p.h.len != 10)
                    continue;
                for (int i = 0; i < 8; i++)
                    file_size = (file_size << 8) | p.data[i];
                window = ((uint32_t)p.data[8] << 8) | p.data[9];
                if (window < 1 || window > RUDP_MAX_WINDOW)
                    continue;
                npkts = (uint32_t)((file_size + RUDP_MAX_PAYLOAD - 1) / RUDP_MAX_PAYLOAD);
                if (!(out = fopen(path, "wb"))) {
                    perror("fopen");
                    return 1;
                }
                peer = from;
                connected = 1;
                start = now_ms();
                printf("connection from %s:%d, expecting %llu bytes (%u packets, window %u)\n",
                       inet_ntoa(from.sin_addr), ntohs(from.sin_port),
                       (unsigned long long)file_size, npkts, window);
            }
            if (same_peer(&from))
                reply(F_SYN | F_ACK, 0); /* re-reply if our SYN-ACK was lost */
            continue;
        }
        if (!connected || !same_peer(&from))
            continue;

        if (p.h.flags & F_DATA) {
            uint32_t seq = p.h.seq;
            received++;
            if (seq < expected) { /* already delivered: our ACK was lost */
                dups++;
                reply(F_ACK | F_DATA, seq);
                continue;
            }
            if (seq >= expected + window || seq > npkts)
                continue; /* outside the window: drop, sender will resend */

            uint32_t i = seq % window;
            if (!have[i]) {
                buf[i] = p;
                have[i] = 1;
                if (seq != expected)
                    reordered++;
            } else {
                dups++;
            }
            reply(F_ACK | F_DATA, seq);

            /* Deliver every in-order packet we now hold. */
            while (have[expected % window] && buf[expected % window].h.seq == expected) {
                rudp_pkt *q = &buf[expected % window];
                if (fwrite(q->data, 1, q->h.len, out) != q->h.len) {
                    perror("fwrite");
                    return 1;
                }
                have[expected % window] = 0;
                expected++;
            }
        } else if ((p.h.flags & F_FIN) && expected > npkts) {
            reply(F_FIN | F_ACK, p.h.seq);
            if (!fin_deadline) {
                /* Linger briefly so a retransmitted FIN still gets an answer. */
                fin_deadline = now_ms() + 500;
                set_recv_timeout(fd, 100);
            }
        }
    }

    fclose(out);
    double secs = (now_ms() - start - 500) / 1000.0;
    printf("received %llu bytes in %.2f s | %llu data packets, %llu duplicates, "
           "%llu reordered, %llu corrupt dropped\n",
           (unsigned long long)file_size, secs, (unsigned long long)received,
           (unsigned long long)dups, (unsigned long long)reordered,
           (unsigned long long)corrupted);
    close(fd);
    return 0;
}
