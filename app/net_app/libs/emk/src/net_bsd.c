#ifndef _WIN32
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif
#include "internal.h"
#ifndef _WIN32
#include <sys/uio.h>
#endif
#if defined(__linux__)
#include <sys/syscall.h>
#endif

#ifndef _WIN32
#include <ifaddrs.h>
#endif

static int g_net_refs;

static int bsd_would_block(void) {
#ifdef _WIN32
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS;
#endif
}

static int bsd_startup(void) {
#ifdef _WIN32
    if (g_net_refs == 0) {
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return EMK_ERR_IO;
    }
#endif
    g_net_refs++;
    return EMK_OK;
}

static void bsd_cleanup(void) {
    if (g_net_refs <= 0) return;
    g_net_refs--;
#ifdef _WIN32
    if (g_net_refs == 0) WSACleanup();
#endif
}

static int bsd_nonblock(emk_fd fd) {
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(fd, FIONBIO, &mode) == 0 ? 0 : -1;
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 ? 0 : -1;
#endif
}

static void bsd_close(emk_fd fd) {
    if (fd == EMK_FD_INVALID) return;
#ifdef _WIN32
    closesocket(fd);
#else
    close(fd);
#endif
}

static void tune_socket(emk_fd fd, int is_tcp) {
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
    if (is_tcp) {
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&yes, sizeof yes);
    } else {
        int buf_sz = 262144;
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, (const char *)&buf_sz, sizeof buf_sz);
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, (const char *)&buf_sz, sizeof buf_sz);
    }
}

static int bind_inet(emk_fd fd, const char *ip, uint16_t port) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (!ip || !ip[0] || strcmp(ip, "0.0.0.0") == 0) addr.sin_addr.s_addr = htonl(INADDR_ANY);
    else if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) return -1;
    return bind(fd, (struct sockaddr *)&addr, sizeof addr) == 0 ? 0 : -1;
}

static emk_fd bsd_tcp_listen(const char *ip, uint16_t port) {
    emk_fd fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == EMK_FD_INVALID) return EMK_FD_INVALID;
    tune_socket(fd, 1);
    if (bind_inet(fd, ip, port) != 0 || listen(fd, 8) != 0 || bsd_nonblock(fd) != 0) {
        bsd_close(fd);
        return EMK_FD_INVALID;
    }
    return fd;
}

static emk_fd bsd_udp_bind(const char *ip, uint16_t port) {
    emk_fd fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd == EMK_FD_INVALID) return EMK_FD_INVALID;
    tune_socket(fd, 0);
    if (bind_inet(fd, ip, port) != 0 || bsd_nonblock(fd) != 0) {
        bsd_close(fd);
        return EMK_FD_INVALID;
    }
    return fd;
}

static int bsd_resolve(const char *host, uint16_t port, struct sockaddr_in *addr) {
    char service[16];
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(service, sizeof service, "%u", (unsigned)port);
    if (getaddrinfo(host, service, &hints, &res) != 0 || !res) return -1;
    memset(addr, 0, sizeof *addr);
    memcpy(addr, res->ai_addr, sizeof *addr);
    freeaddrinfo(res);
    return 0;
}

static emk_fd bsd_tcp_connect(const char *host, uint16_t port, int *immediate) {
    struct sockaddr_in addr;
    if (bsd_resolve(host, port, &addr) != 0) return EMK_FD_INVALID;
    emk_fd fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == EMK_FD_INVALID) return EMK_FD_INVALID;
    tune_socket(fd, 1);
    bsd_nonblock(fd);
    int rc = connect(fd, (struct sockaddr *)&addr, sizeof addr);
    if (rc == 0) {
        *immediate = 1;
        return fd;
    }
    if (bsd_would_block()) {
        *immediate = 0;
        return fd;
    }
    bsd_close(fd);
    return EMK_FD_INVALID;
}

static int bsd_tcp_accept(emk_fd srv, emk_fd *out, char *ip, size_t iplen, uint16_t *port) {
    struct sockaddr_in addr;
    emk_socklen sl = sizeof addr;
    emk_fd fd = accept(srv, (struct sockaddr *)&addr, &sl);
    if (fd == EMK_FD_INVALID) return bsd_would_block() ? 0 : -1;
    tune_socket(fd, 1);
    bsd_nonblock(fd);
    if (ip && iplen) inet_ntop(AF_INET, &addr.sin_addr, ip, (emk_socklen)iplen);
    if (port) *port = ntohs(addr.sin_port);
    *out = fd;
    return 1;
}

static int bsd_socket_error(emk_fd fd) {
    int err = 0;
    emk_socklen sl = sizeof err;
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&err, &sl) != 0) return -1;
    return err;
}

static int bsd_send(emk_fd fd, const uint8_t *buf, size_t len) {
    int n = send(fd, (const char *)buf, (int)len, 0);
    if (n < 0) return bsd_would_block() ? 0 : -1;
    return n;
}

static int bsd_recv(emk_fd fd, uint8_t *buf, size_t cap) {
    int n = recv(fd, (char *)buf, (int)cap, 0);
    if (n < 0) return bsd_would_block() ? 0 : -1;
    if (n == 0) return -1;
    return n;
}

static int bsd_sendto(emk_fd fd, const uint8_t *buf, size_t len, const struct sockaddr_in *addr) {
    int n = sendto(fd, (const char *)buf, (int)len, 0, (const struct sockaddr *)addr, sizeof *addr);
    if (n < 0) return bsd_would_block() ? 0 : -1;
    return n;
}

#ifndef _WIN32
static int bsd_sendv(emk_fd fd, const emk_io *io, int n) {
    int sent = 0;
    int at = 0;
    if (!io || n <= 0) return 0;
    while (at < n) {
        struct iovec vec[32];
        size_t full = 0;
        int chunk = n - at;
        if (chunk > 32) chunk = 32;
        for (int i = 0; i < chunk; i++) {
            vec[i].iov_base = (void *)io[at + i].base;
            vec[i].iov_len = io[at + i].len;
            full += io[at + i].len;
        }
        ssize_t r = writev(fd, vec, chunk);
        if (r < 0) return sent > 0 ? sent : (bsd_would_block() ? 0 : -1);
        sent += (int)r;
        if ((size_t)r < full) return sent;
        at += chunk;
    }
    return sent;
}
#endif

#if defined(__linux__) && defined(SYS_sendmmsg)
static int bsd_sendm(emk_fd fd, const emk_dgram *pkts, int n, const struct sockaddr_in *addr) {
    int sent = 0;
    if (!pkts || n <= 0 || !addr) return 0;
    while (sent < n) {
        struct iovec vec[48];
        struct mmsghdr msg[16];
        int chunk = n - sent;
        int used = 0;
        if (chunk > 16) chunk = 16;
        memset(msg, 0, sizeof msg);
        for (int i = 0; i < chunk; i++) {
            const emk_dgram *d = &pkts[sent + i];
            if (d->nio <= 0 || used + d->nio > 48) {
                chunk = i;
                break;
            }
            msg[i].msg_hdr.msg_name = (void *)addr;
            msg[i].msg_hdr.msg_namelen = sizeof *addr;
            msg[i].msg_hdr.msg_iov = &vec[used];
            msg[i].msg_hdr.msg_iovlen = (size_t)d->nio;
            for (int k = 0; k < d->nio; k++) {
                vec[used + k].iov_base = (void *)d->io[k].base;
                vec[used + k].iov_len = d->io[k].len;
            }
            used += d->nio;
        }
        if (chunk <= 0) return sent > 0 ? sent : -1;
        int r = (int)syscall(SYS_sendmmsg, fd, msg, (unsigned)chunk, 0);
        if (r < 0) return sent > 0 ? sent : (bsd_would_block() ? 0 : -1);
        sent += r;
        if (r < chunk) return sent;
    }
    return sent;
}
#endif

static int bsd_recvfrom(emk_fd fd, uint8_t *buf, size_t cap, struct sockaddr_in *addr) {
    emk_socklen sl = sizeof *addr;
    int n = recvfrom(fd, (char *)buf, (int)cap, 0, (struct sockaddr *)addr, &sl);
    if (n < 0) return bsd_would_block() ? 0 : -1;
    return n;
}

static int ipv4_score(uint32_t host) {
    if (host == 0 || (host >> 24) == 127) return 0;
    if ((host >> 16) == 0xA9FEu) return 1; /* 169.254/16 link-local */
    return 2;
}

static int bsd_local_ipv4(char *out, size_t cap) {
    emk_fd fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd == EMK_FD_INVALID) return -1;
    struct sockaddr_in remote, local;
    memset(&remote, 0, sizeof remote);
    remote.sin_family = AF_INET;
    remote.sin_port = htons(80);
    inet_pton(AF_INET, "8.8.8.8", &remote.sin_addr);
    int rc = -1;
    if (connect(fd, (struct sockaddr *)&remote, sizeof remote) == 0) {
        emk_socklen sl = sizeof local;
        if (getsockname(fd, (struct sockaddr *)&local, &sl) == 0 &&
            ipv4_score(ntohl(local.sin_addr.s_addr)) > 0) {
            if (inet_ntop(AF_INET, &local.sin_addr, out, (emk_socklen)cap)) rc = 0;
        }
    }
    bsd_close(fd);
    if (rc == 0) return 0;
#ifndef _WIN32
    struct ifaddrs *ifs = NULL;
    if (getifaddrs(&ifs) != 0) return -1;
    int best = 0;
    for (struct ifaddrs *p = ifs; p; p = p->ifa_next) {
        struct sockaddr_in *in;
        char tmp[64];
        int score;
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        in = (struct sockaddr_in *)p->ifa_addr;
        score = ipv4_score(ntohl(in->sin_addr.s_addr));
        if (score <= best) continue;
        if (!inet_ntop(AF_INET, &in->sin_addr, tmp, sizeof tmp)) continue;
        emk_strlcpy(out, tmp, cap);
        best = score;
        rc = 0;
        if (best >= 2) break;
    }
    freeifaddrs(ifs);
#endif
    return rc;
}

static int bsd_getpeername(emk_fd fd, struct sockaddr_in *addr) {
    emk_socklen sl = sizeof *addr;
    memset(addr, 0, sizeof *addr);
    return getpeername(fd, (struct sockaddr *)addr, &sl) == 0 ? 0 : -1;
}

static int bsd_getsockname(emk_fd fd, struct sockaddr_in *addr) {
    emk_socklen sl = sizeof *addr;
    memset(addr, 0, sizeof *addr);
    return getsockname(fd, (struct sockaddr *)addr, &sl) == 0 ? 0 : -1;
}

static int bsd_wait(emk_fd *fds, int *events, int n, int timeout_ms) {
    fd_set rd, wr, er;
    FD_ZERO(&rd);
    FD_ZERO(&wr);
    FD_ZERO(&er);
    int maxfd = 0;
    int active = 0;
    for (int i = 0; i < n; i++) {
        int want = events[i];
        events[i] = 0;
        if (fds[i] == EMK_FD_INVALID) continue;
        if (want & 1) FD_SET(fds[i], &rd);
        if (want & 2) FD_SET(fds[i], &wr);
        FD_SET(fds[i], &er);
        active++;
#ifndef _WIN32
        if (fds[i] > maxfd) maxfd = fds[i];
#endif
    }
    struct timeval tv;
    struct timeval *tvp = NULL;
    if (timeout_ms >= 0) {
        tv.tv_sec = timeout_ms / 1000;
        tv.tv_usec = (timeout_ms % 1000) * 1000;
        tvp = &tv;
    }
    if (!active) {
        if (timeout_ms > 0) select(0, NULL, NULL, NULL, tvp);
        return 0;
    }
    int rc = select(maxfd + 1, &rd, &wr, &er, tvp);
    if (rc < 0) {
#ifdef _WIN32
        if (WSAGetLastError() == WSAEINTR) return 0;
#else
        if (errno == EINTR) return 0;
#endif
        return -1;
    }
    for (int i = 0; i < n; i++) {
        if (fds[i] == EMK_FD_INVALID) continue;
        if (FD_ISSET(fds[i], &rd)) events[i] |= 1;
        if (FD_ISSET(fds[i], &wr)) events[i] |= 2;
        if (FD_ISSET(fds[i], &er)) events[i] |= 4;
    }
    return rc;
}

static const emk_net_ops g_bsd = {
    bsd_startup, bsd_cleanup, bsd_tcp_listen, bsd_udp_bind, bsd_tcp_connect, bsd_tcp_accept,
    bsd_close,   bsd_socket_error, bsd_send, bsd_recv, bsd_sendto, bsd_recvfrom, bsd_resolve,
    bsd_local_ipv4, bsd_getpeername, bsd_getsockname, bsd_wait,
#ifndef _WIN32
    bsd_sendv,
#else
    NULL,
#endif
#if defined(__linux__) && defined(SYS_sendmmsg)
    bsd_sendm
#else
    NULL
#endif
};

const emk_net_ops *emk_net_builtin(void) { return &g_bsd; }
