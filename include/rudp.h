/*
 * rudp.h - Reliable file transfer over UDP.
 *
 * Wire format (all fields in network byte order):
 *
 *   0       4       8      10     12      16
 *   +-------+-------+------+------+-------+----------------+
 *   |  seq  |  ack  |flags | len  | crc32 | payload (len)  |
 *   +-------+-------+------+------+-------+----------------+
 *
 * crc32 covers the header (with crc = 0) plus the payload.
 */
#ifndef RUDP_H
#define RUDP_H

#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#define RUDP_MAX_PAYLOAD 1024
#define RUDP_MAX_WINDOW  256

enum rudp_flags {
    F_SYN  = 1 << 0, /* open connection; payload = 8-byte file size        */
    F_ACK  = 1 << 1, /* acknowledges the packet whose seq is in 'ack'       */
    F_FIN  = 1 << 2, /* sender is done                                       */
    F_DATA = 1 << 3, /* payload carries file bytes                           */
};

#pragma pack(push, 1)
typedef struct {
    uint32_t seq;
    uint32_t ack;
    uint16_t flags;
    uint16_t len;
    uint32_t crc;
} rudp_hdr;
#pragma pack(pop)

typedef struct {
    rudp_hdr h;
    uint8_t  data[RUDP_MAX_PAYLOAD];
} rudp_pkt;

/* packet.c */
uint32_t crc32(const void *buf, size_t n);
size_t   pkt_seal(rudp_pkt *p);               /* host -> wire, returns bytes to send */
int      pkt_open(rudp_pkt *p, size_t nbytes); /* wire -> host, 0 if valid, -1 if bad */

/* net.c: UDP send with simulated loss/corruption for testing */
void    sim_init(double loss, double corrupt, unsigned seed);
ssize_t lossy_sendto(int fd, const void *buf, size_t n,
                     const struct sockaddr *addr, socklen_t addrlen);
double  now_ms(void);
int     set_recv_timeout(int fd, int ms);

#endif
