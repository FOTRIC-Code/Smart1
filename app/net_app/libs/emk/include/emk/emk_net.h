/*
 * 网络口。协议代码不直接调用 socket / WSAPoll / poll。
 *
 * 默认实现是 BSD 套接字，Windows 和 Linux 都用它，等待用 select。
 * RTOS 上的 lwIP 打开 EMK_NET_LWIP，并让 LWIP_COMPAT_SOCKETS 为 1。
 * 完全没有这套接口时，编译加 EMK_NET_NONE，在 emk_server_create 之前 emk_net_set。
 */
#ifndef EMK_NET_H
#define EMK_NET_H

#include "emk/emk.h"

#if defined(EMK_NET_LWIP)
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
typedef int emk_fd;
typedef socklen_t emk_socklen;
#define EMK_FD_INVALID (-1)
#elif defined(EMK_NET_NONE)
typedef int emk_fd;
typedef int emk_socklen;
#define EMK_FD_INVALID (-1)
#ifndef EMK_NET_HAVE_SOCKETS
#ifndef AF_INET
#define AF_INET 2
#endif
struct in_addr {
    uint32_t s_addr;
};
struct sockaddr_in {
    uint16_t sin_family;
    uint16_t sin_port;
    struct in_addr sin_addr;
    uint8_t sin_zero[8];
};
#endif
#elif defined(_WIN32)
#ifndef FD_SETSIZE
#define FD_SETSIZE 128
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET emk_fd;
typedef int emk_socklen;
#define EMK_FD_INVALID INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
typedef int emk_fd;
typedef socklen_t emk_socklen;
#define EMK_FD_INVALID (-1)
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* 一段待发送字节。base 在调用返回前必须保持有效。 */
typedef struct emk_io {
    const uint8_t *base;
    size_t len;
} emk_io;

/* 一个 UDP 包，由多段拼成，中间不再拷贝。 */
typedef struct emk_dgram {
    const emk_io *io;
    int nio;
} emk_dgram;

/*
 * wait 的 events：进入时 1 表示读、2 表示写。
 * 返回后同一位置改成就绪位：1 读，2 写，4 出错。
 * timeout_ms < 0 一直等，0 立即返回。返回值是就绪个数，出错为 -1。
 * sendv / sendm 可以为 NULL，调用方会退回逐段 send / sendto。
 * sendv 返回已写入字节数，0 表示暂时写不进，-1 表示出错。
 * sendm 返回已发出的数据报个数，0 表示暂时发不出去，-1 表示出错。
 */
typedef struct emk_net_ops {
    int (*startup)(void);
    void (*cleanup)(void);
    emk_fd (*tcp_listen)(const char *ip, uint16_t port);
    emk_fd (*udp_bind)(const char *ip, uint16_t port);
    emk_fd (*tcp_connect)(const char *host, uint16_t port, int *immediate);
    int (*tcp_accept)(emk_fd srv, emk_fd *out, char *ip, size_t iplen, uint16_t *port);
    void (*close)(emk_fd fd);
    int (*socket_error)(emk_fd fd);
    int (*send)(emk_fd fd, const uint8_t *buf, size_t len);
    int (*recv)(emk_fd fd, uint8_t *buf, size_t cap);
    int (*sendto)(emk_fd fd, const uint8_t *buf, size_t len, const struct sockaddr_in *addr);
    int (*recvfrom)(emk_fd fd, uint8_t *buf, size_t cap, struct sockaddr_in *addr);
    int (*resolve)(const char *host, uint16_t port, struct sockaddr_in *addr);
    int (*local_ipv4)(char *out, size_t cap);
    int (*getpeername)(emk_fd fd, struct sockaddr_in *addr);
    int (*getsockname)(emk_fd fd, struct sockaddr_in *addr);
    int (*wait)(emk_fd *fds, int *events, int n, int timeout_ms);
    int (*sendv)(emk_fd fd, const emk_io *io, int n);
    int (*sendm)(emk_fd fd, const emk_dgram *pkts, int n, const struct sockaddr_in *addr);
} emk_net_ops;

void emk_net_set(const emk_net_ops *ops);
const emk_net_ops *emk_net_builtin(void);

#ifdef __cplusplus
}
#endif

#endif
