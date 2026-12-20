#include "telemetry.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

bool telemetry_rx_open(telemetry_rx_t *rx, int port) {
    memset(rx, 0, sizeof(*rx));
    rx->sock_fd = -1;

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        fprintf(stderr, "[telemetry] socket failed: %s\n", strerror(errno));
        return false;
    }

    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)(port > 0 ? port : TELEMETRY_UDP_PORT));

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        fprintf(stderr, "[telemetry] bind port %d failed: %s\n", port, strerror(errno));
        close(fd);
        return false;
    }

    rx->sock_fd = fd;
    printf("[telemetry] listening on UDP port %d\n", port > 0 ? port : TELEMETRY_UDP_PORT);
    return true;
}

void telemetry_rx_close(telemetry_rx_t *rx) {
    if (!rx) {
        return;
    }
    if (rx->sock_fd >= 0) {
        close(rx->sock_fd);
        rx->sock_fd = -1;
    }
}

bool telemetry_rx_poll(telemetry_rx_t *rx, telemetry_packet_t *out) {
    if (!rx || rx->sock_fd < 0 || !out) {
        return false;
    }

    telemetry_packet_t pkt;
    bool got = false;

    for (;;) {
        ssize_t n = recv(rx->sock_fd, &pkt, sizeof(pkt), 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                break;
            }
            break;
        }
        if ((size_t)n == sizeof(pkt) &&
            memcmp(pkt.magic, TELEMETRY_MAGIC, 4) == 0 &&
            pkt.version == TELEMETRY_VERSION) {
            *out = pkt;
            got = true;
        }
    }

    return got;
}
