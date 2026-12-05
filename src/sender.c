/*
 * sender.c - sends a file over UDP using a selective-repeat sliding window.
 *
 * Two threads share the window:
 *   main thread : fills the window with new packets and retransmits any
 *                 packet whose timer has expired
 *   ack thread  : receives ACKs, marks packets done, samples RTT and
 *                 slides the window forward
 *
 * Retransmission timeout follows RFC 6298 (SRTT/RTTVAR) with Karn's
 * algorithm: RTT is never sampled from a retransmitted packet, and the
 * RTO doubles after a timeout.
 */
#include <arpa/inet.h>
#include <fcntl.h>
#include <getopt.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "rudp.h"

#define MIN_RTO_MS     20.0
#define MAX_RTO_MS     3000.0
#define INIT_RTO_MS    200.0
#define CTRL_TRIES     30
#define DUP_THRESHOLD  3 /* later ACKs seen before fast retransmit (like TCP) */

typedef struct {
    uint32_t seq;
    int      inflight;
    int      acked;
    int      retx;
    int      skipped; /* ACKs for later packets since this one was sent */
    double   sent_at;
    size_t   wire_len;
    rudp_pkt pkt; /* already sealed, so a resend is a plain memcpy-free send */
} slot_t;

static struct {
    int                fd;
    struct sockaddr_in peer;
    int                file_fd;
    uint64_t           file_size;
    uint32_t           npkts;
    uint32_t           window;

    uint32_t base; /* oldest unacknowledged seq */
    uint32_t next; /* next seq never sent       */
    slot_t   slots[RUDP_MAX_WINDOW];

    double srtt, rttvar, rto;
    int    have_rtt;

    uint64_t sent, retransmits, fast_retransmits, acks, bad_acks;
    int      done;

    pthread_mutex_t mu;
    pthread_cond_t  cv;
} S = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

static void die(const char *msg)
{
    perror(msg);
    exit(1);
}

/* RFC 6298 section 2. */
static void rtt_sample(double r)
{
    if (!S.have_rtt) {
        S.srtt = r;
        S.rttvar = r / 2;
        S.have_rtt = 1;
    } else {
        double diff = S.srtt > r ? S.srtt - r : r - S.srtt;
        S.rttvar = 0.75 * S.rttvar + 0.25 * diff;
        S.srtt = 0.875 * S.srtt + 0.125 * r;
    }
    S.rto = S.srtt + 4 * S.rttvar;
    if (S.rto < MIN_RTO_MS) S.rto = MIN_RTO_MS;
    if (S.rto > MAX_RTO_MS) S.rto = MAX_RTO_MS;
}

static void transmit(slot_t *s, int is_retx)
{
    lossy_sendto(S.fd, &s->pkt, s->wire_len,
                 (struct sockaddr *)&S.peer, sizeof S.peer);
    s->sent_at = now_ms();
    s->skipped = 0;
    S.sent++;
    if (is_retx) {
        s->retx++;
        S.retransmits++;
    }
}

static void load_slot(uint32_t seq)
{
    slot_t *s = &S.slots[seq % S.window];
    off_t off = (off_t)(seq - 1) * RUDP_MAX_PAYLOAD;
    uint64_t left = S.file_size - (uint64_t)off;
    uint16_t len = left < RUDP_MAX_PAYLOAD ? (uint16_t)left : RUDP_MAX_PAYLOAD;

    memset(&s->pkt.h, 0, sizeof s->pkt.h);
    if (pread(S.file_fd, s->pkt.data, len, off) != len)
        die("pread");
    s->pkt.h.seq = seq;
    s->pkt.h.flags = F_DATA;
    s->pkt.h.len = len;
    s->wire_len = pkt_seal(&s->pkt);
    s->seq = seq;
    s->inflight = 1;
    s->acked = 0;
    s->retx = 0;
    s->skipped = 0;
}

static void *ack_thread(void *arg)
{
    (void)arg;
    rudp_pkt p;
    for (;;) {
        ssize_t n = recv(S.fd, &p, sizeof p, 0);

        pthread_mutex_lock(&S.mu);
        if (S.done) {
            pthread_mutex_unlock(&S.mu);
            return NULL;
        }
        if (n < 0) {
            pthread_mutex_unlock(&S.mu);
            continue; /* receive timeout: re-check 'done' */
        }
        if (pkt_open(&p, (size_t)n) != 0) {
            S.bad_acks++;
            pthread_mutex_unlock(&S.mu);
            continue;
        }
        if ((p.h.flags & (F_ACK | F_DATA)) == (F_ACK | F_DATA)) {
            uint32_t a = p.h.ack;
            if (a >= S.base && a < S.next) {
                slot_t *s = &S.slots[a % S.window];
                if (s->inflight && s->seq == a && !s->acked) {
                    s->acked = 1;
                    S.acks++;
                    if (s->retx == 0) /* Karn: skip ambiguous samples */
                        rtt_sample(now_ms() - s->sent_at);

                    /* Fast retransmit: if DUP_THRESHOLD packets that were
                     * sent AFTER an unacked packet have been ACKed, that
                     * packet is almost certainly lost, so resend it now
                     * instead of waiting for its timer. Counting only
                     * later-sent packets stops a fresh retransmission from
                     * being resent again before its own ACK could arrive. */
                    for (uint32_t q = S.base; q < a; q++) {
                        slot_t *o = &S.slots[q % S.window];
                        if (!o->acked && s->sent_at > o->sent_at &&
                            ++o->skipped == DUP_THRESHOLD) {
                            transmit(o, 1);
                            S.fast_retransmits++;
                        }
                    }
                }
                while (S.base < S.next && S.slots[S.base % S.window].acked) {
                    S.slots[S.base % S.window].inflight = 0;
                    S.base++;
                }
                pthread_cond_signal(&S.cv);
            }
        }
        pthread_mutex_unlock(&S.mu);
    }
}

/* Send a control packet and wait for a reply carrying want_flags. */
static int control_exchange(uint16_t flags, uint32_t seq,
                            const void *payload, uint16_t len, uint16_t want_flags)
{
    set_recv_timeout(S.fd, 50);
    for (int attempt = 0; attempt < CTRL_TRIES; attempt++) {
        rudp_pkt p = { 0 };
        p.h.seq = seq;
        p.h.flags = flags;
        p.h.len = len;
        if (len)
            memcpy(p.data, payload, len);
        size_t wire = pkt_seal(&p);
        lossy_sendto(S.fd, &p, wire, (struct sockaddr *)&S.peer, sizeof S.peer);

        double deadline = now_ms() + 200;
        while (now_ms() < deadline) {
            rudp_pkt r;
            ssize_t n = recv(S.fd, &r, sizeof r, 0);
            if (n < 0 || pkt_open(&r, (size_t)n) != 0)
                continue;
            if ((r.h.flags & want_flags) == want_flags && r.h.ack == seq)
                return 0;
        }
    }
    return -1;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s <host> <port> <file> [-w window] [-l loss] [-c corrupt] [-s seed]\n"
            "  -w  window size in packets (1-%d, default 64)\n"
            "  -l  simulated packet loss probability (0-1)\n"
            "  -c  simulated corruption probability (0-1)\n",
            prog, RUDP_MAX_WINDOW);
    exit(2);
}

int main(int argc, char **argv)
{
    double loss = 0, corrupt = 0;
    unsigned seed = 1;
    S.window = 64;

    int opt;
    while ((opt = getopt(argc, argv, "w:l:c:s:")) != -1) {
        switch (opt) {
        case 'w': S.window = (uint32_t)atoi(optarg); break;
        case 'l': loss = atof(optarg); break;
        case 'c': corrupt = atof(optarg); break;
        case 's': seed = (unsigned)atoi(optarg); break;
        default: usage(argv[0]);
        }
    }
    if (argc - optind != 3 || S.window < 1 || S.window > RUDP_MAX_WINDOW)
        usage(argv[0]);
    const char *host = argv[optind], *path = argv[optind + 2];
    int port = atoi(argv[optind + 1]);

    sim_init(loss, corrupt, seed);

    if ((S.file_fd = open(path, O_RDONLY)) < 0)
        die("open");
    struct stat st;
    if (fstat(S.file_fd, &st) < 0)
        die("fstat");
    S.file_size = (uint64_t)st.st_size;
    S.npkts = (uint32_t)((S.file_size + RUDP_MAX_PAYLOAD - 1) / RUDP_MAX_PAYLOAD);

    if ((S.fd = socket(AF_INET, SOCK_DGRAM, 0)) < 0)
        die("socket");
    S.peer.sin_family = AF_INET;
    S.peer.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &S.peer.sin_addr) != 1) {
        fprintf(stderr, "bad IPv4 address: %s\n", host);
        return 2;
    }

    /* Handshake: SYN carries file size (8 bytes) and window (2 bytes). */
    uint8_t syn[10];
    uint64_t sz = S.file_size;
    for (int i = 7; i >= 0; i--, sz >>= 8)
        syn[i] = (uint8_t)sz;
    syn[8] = (uint8_t)(S.window >> 8);
    syn[9] = (uint8_t)S.window;
    if (control_exchange(F_SYN, 0, syn, sizeof syn, F_SYN | F_ACK) != 0) {
        fprintf(stderr, "handshake failed: no SYN-ACK from receiver\n");
        return 1;
    }

    double start = now_ms();
    S.base = S.next = 1;
    S.rto = INIT_RTO_MS;

    pthread_t tid;
    set_recv_timeout(S.fd, 50);
    if (pthread_create(&tid, NULL, ack_thread, NULL) != 0)
        die("pthread_create");

    pthread_mutex_lock(&S.mu);
    while (S.base <= S.npkts) {
        /* 1. Fill the window with new packets. */
        while (S.next < S.base + S.window && S.next <= S.npkts) {
            load_slot(S.next);
            transmit(&S.slots[S.next % S.window], 0);
            S.next++;
        }

        /* 2. Retransmit anything whose timer expired. */
        double t = now_ms();
        int timed_out = 0;
        for (uint32_t seq = S.base; seq < S.next; seq++) {
            slot_t *s = &S.slots[seq % S.window];
            if (!s->acked && t - s->sent_at >= S.rto) {
                transmit(s, 1);
                timed_out = 1;
            }
        }
        if (timed_out) { /* exponential backoff (RFC 6298 5.5) */
            S.rto *= 2;
            if (S.rto > MAX_RTO_MS) S.rto = MAX_RTO_MS;
        }

        /* 3. Sleep until an ACK arrives or 2 ms pass. */
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 2 * 1000 * 1000;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&S.cv, &S.mu, &ts);
    }
    S.done = 1;
    pthread_mutex_unlock(&S.mu);
    pthread_join(tid, NULL);

    double elapsed = now_ms() - start;

    if (control_exchange(F_FIN, S.npkts + 1, NULL, 0, F_FIN | F_ACK) != 0)
        fprintf(stderr, "warning: no FIN-ACK (receiver may have already closed)\n");

    double secs = elapsed / 1000.0;
    printf("sent %llu bytes in %.2f s (%.2f MB/s)\n",
           (unsigned long long)S.file_size, secs,
           secs > 0 ? S.file_size / secs / 1e6 : 0.0);
    printf("packets: %u data, %llu transmissions, %llu retransmits (%.1f%%, %llu fast), %llu corrupt ACKs dropped\n",
           S.npkts, (unsigned long long)S.sent, (unsigned long long)S.retransmits,
           S.sent ? 100.0 * S.retransmits / S.sent : 0.0,
           (unsigned long long)S.fast_retransmits, (unsigned long long)S.bad_acks);
    printf("rtt: srtt %.3f ms, final rto %.1f ms, window %u\n", S.srtt, S.rto, S.window);

    close(S.fd);
    close(S.file_fd);
    return 0;
}
