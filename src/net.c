/* net.c - socket helpers and a lossy channel simulator. */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "rudp.h"

static double sim_loss, sim_corrupt;
static unsigned sim_seed = 1;
static pthread_mutex_t sim_lock = PTHREAD_MUTEX_INITIALIZER;

void sim_init(double loss, double corrupt, unsigned seed)
{
    sim_loss = loss;
    sim_corrupt = corrupt;
    sim_seed = seed ? seed : 1;
}

static double rnd(void)
{
    pthread_mutex_lock(&sim_lock);
    double r = (double)rand_r(&sim_seed) / RAND_MAX;
    pthread_mutex_unlock(&sim_lock);
    return r;
}

/*
 * Drops a packet with probability sim_loss and flips one byte with
 * probability sim_corrupt, so the protocol can be tested on localhost
 * as if it were running over a bad wireless link.
 */
ssize_t lossy_sendto(int fd, const void *buf, size_t n,
                     const struct sockaddr *addr, socklen_t addrlen)
{
    if (sim_loss > 0 && rnd() < sim_loss)
        return (ssize_t)n; /* pretend it was sent */

    if (sim_corrupt > 0 && rnd() < sim_corrupt) {
        uint8_t tmp[sizeof(rudp_pkt)];
        memcpy(tmp, buf, n);
        tmp[(size_t)(rnd() * (n - 1))] ^= 0x5A;
        return sendto(fd, tmp, n, 0, addr, addrlen);
    }
    return sendto(fd, buf, n, 0, addr, addrlen);
}

double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

int set_recv_timeout(int fd, int ms)
{
    struct timeval tv = { .tv_sec = ms / 1000, .tv_usec = (ms % 1000) * 1000 };
    return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}
