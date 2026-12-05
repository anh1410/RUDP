/* packet.c - CRC32 and packet (de)serialisation. */
#include <arpa/inet.h>
#include <pthread.h>
#include <string.h>

#include "rudp.h"

static uint32_t crc_table[256];
static pthread_once_t crc_once = PTHREAD_ONCE_INIT;

/* Standard CRC-32 (IEEE 802.3, reflected polynomial 0xEDB88320). */
static void crc_build(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[i] = c;
    }
}

uint32_t crc32(const void *buf, size_t n)
{
    pthread_once(&crc_once, crc_build);
    const uint8_t *p = buf;
    uint32_t c = 0xFFFFFFFFu;
    while (n--)
        c = crc_table[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

size_t pkt_seal(rudp_pkt *p)
{
    size_t len = p->h.len;
    p->h.seq   = htonl(p->h.seq);
    p->h.ack   = htonl(p->h.ack);
    p->h.flags = htons(p->h.flags);
    p->h.len   = htons(p->h.len);
    p->h.crc   = 0;
    size_t total = sizeof(rudp_hdr) + len;
    p->h.crc = htonl(crc32(p, total));
    return total;
}

int pkt_open(rudp_pkt *p, size_t nbytes)
{
    if (nbytes < sizeof(rudp_hdr))
        return -1;
    uint16_t len = ntohs(p->h.len);
    if (len > RUDP_MAX_PAYLOAD || sizeof(rudp_hdr) + len != nbytes)
        return -1;

    uint32_t got = ntohl(p->h.crc);
    p->h.crc = 0;
    if (crc32(p, nbytes) != got)
        return -1;

    p->h.seq   = ntohl(p->h.seq);
    p->h.ack   = ntohl(p->h.ack);
    p->h.flags = ntohs(p->h.flags);
    p->h.len   = len;
    return 0;
}
