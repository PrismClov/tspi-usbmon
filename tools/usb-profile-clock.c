/* SPDX-License-Identifier: MIT */
/* Loopback clock sampler for an adb-forwarded USB connection. */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

int main(void)
{
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
    };
    socklen_t size = sizeof(addr);
    int server = socket(AF_INET, SOCK_STREAM, 0);
    if (server < 0 || bind(server, (struct sockaddr *)&addr, size) ||
        listen(server, 2) || getsockname(server, (struct sockaddr *)&addr, &size))
        return 1;
    signal(SIGPIPE, SIG_IGN);
    printf("%u\n", ntohs(addr.sin_port));
    fflush(stdout);
    for (;;) {
        int client = accept(server, NULL, NULL);
        if (client < 0) {
            if (errno == EINTR) continue;
            return 1;
        }
        int one = 1;
        char request;
        setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        while (read(client, &request, 1) == 1) {
            struct timespec ts;
            if (clock_gettime(CLOCK_MONOTONIC, &ts)) break;
            uint64_t ns = (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
            /* RK3566 uses little endian, matching the probe's <Q format. */
            if (write(client, &ns, sizeof(ns)) != sizeof(ns)) break;
        }
        close(client);
    }
}
