/* test_packet.c - unit tests for CRC32 and packet sealing/validation. */
#include <stdio.h>
#include <string.h>

#include "rudp.h"

static int failures;
#define CHECK(cond, name)                                         \
    do {                                                          \
        if (cond) printf("  ok    %s\n", name);                   \
        else { printf("  FAIL  %s\n", name); failures++; }        \
    } while (0)

static rudp_pkt make(uint32_t seq, const char *msg)
{
    rudp_pkt p = { 0 };
    p.h.seq = seq;
    p.h.ack = 7;
    p.h.flags = F_DATA;
    p.h.len = (uint16_t)strlen(msg);
    memcpy(p.data, msg, p.h.len);
    return p;
}

int main(void)
{
    printf("crc32\n");
    CHECK(crc32("123456789", 9) == 0xCBF43926u, "matches IEEE check value");
    CHECK(crc32("", 0) == 0, "empty input");

    printf("seal/open\n");
    rudp_pkt p = make(42, "hello qualcomm");
    size_t n = pkt_seal(&p);
    CHECK(n == sizeof(rudp_hdr) + 14, "wire length = header + payload");
    CHECK(pkt_open(&p, n) == 0, "valid packet accepted");
    CHECK(p.h.seq == 42 && p.h.ack == 7 && p.h.flags == F_DATA && p.h.len == 14,
          "header fields round-trip");
    CHECK(memcmp(p.data, "hello qualcomm", 14) == 0, "payload round-trips");

    printf("corruption detection\n");
    int caught = 0, total = 0;
    for (size_t byte = 0; byte < n; byte++) {
        for (int bit = 0; bit < 8; bit++) {
            rudp_pkt q = make(42, "hello qualcomm");
            size_t m = pkt_seal(&q);
            ((uint8_t *)&q)[byte] ^= (uint8_t)(1u << bit);
            total++;
            if (pkt_open(&q, m) != 0)
                caught++;
        }
    }
    printf("  %d/%d single-bit flips detected\n", caught, total);
    CHECK(caught == total, "every single-bit flip rejected");

    rudp_pkt t = make(1, "abc");
    size_t tn = pkt_seal(&t);
    CHECK(pkt_open(&t, tn - 1) != 0, "truncated packet rejected");
    CHECK(pkt_open(&t, 3) != 0, "runt packet rejected");

    rudp_pkt big = make(1, "x");
    big.h.len = RUDP_MAX_PAYLOAD + 1;
    size_t bn = sizeof(rudp_hdr) + 1;
    pkt_seal(&big);
    CHECK(pkt_open(&big, bn) != 0, "oversized length field rejected");

    printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures != 0;
}
