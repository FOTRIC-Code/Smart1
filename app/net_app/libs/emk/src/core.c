#include "internal.h"

#define EMK_LIBC_MALLOC malloc
#define EMK_LIBC_FREE free

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <time.h>
#endif

static emk_sys g_sys;
static const emk_net_ops *g_net_user;

void emk_sys_set(const emk_sys *sys) {
    if (!sys) memset(&g_sys, 0, sizeof g_sys);
    else g_sys = *sys;
}

void *emk_malloc(size_t n) {
    if (g_sys.mem_alloc) return g_sys.mem_alloc(n);
    return EMK_LIBC_MALLOC(n);
}

void *emk_calloc(size_t n, size_t sz) {
    if (n && sz > ((size_t)-1) / n) return NULL;
    size_t bytes = n * sz;
    void *p = emk_malloc(bytes ? bytes : 1);
    if (p && bytes) memset(p, 0, bytes);
    return p;
}

void emk_free(void *p) {
    if (!p) return;
    if (g_sys.mem_free) g_sys.mem_free(p);
    else EMK_LIBC_FREE(p);
}

static int host_is_little(void) {
    uint16_t x = 1;
    return *(uint8_t *)&x == 1;
}

uint16_t emk_htons(uint16_t v) {
    if (!host_is_little()) return v;
    return (uint16_t)((v << 8) | (v >> 8));
}

uint16_t emk_ntohs(uint16_t v) { return emk_htons(v); }

static uint32_t emk_htonl(uint32_t v) {
    if (!host_is_little()) return v;
    return (v << 24) | ((v << 8) & 0x00ff0000u) | ((v >> 8) & 0x0000ff00u) | (v >> 24);
}

int emk_ipv4_pton(const char *s, uint32_t *out_be) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    char tail = 0;
    if (!s || !out_be) return -1;
    if (sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) return -1;
    if (a > 255 || b > 255 || c > 255 || d > 255) return -1;
    *out_be = emk_htonl((a << 24) | (b << 16) | (c << 8) | d);
    return 0;
}

static const emk_net_ops *emk_net(void) {
    if (g_net_user) return g_net_user;
    return emk_net_builtin();
}

void emk_net_set(const emk_net_ops *ops) { g_net_user = ops; }

int emk_net_startup(void) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->startup) return EMK_ERR_IO;
    return n->startup();
}

void emk_net_cleanup(void) {
    const emk_net_ops *n = emk_net();
    if (n && n->cleanup) n->cleanup();
}

void emk_fd_close(emk_fd fd) {
    const emk_net_ops *n = emk_net();
    if (n && n->close) n->close(fd);
}

emk_fd emk_tcp_listen(const char *ip, uint16_t port) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->tcp_listen) return EMK_FD_INVALID;
    return n->tcp_listen(ip, port);
}

emk_fd emk_udp_bind(const char *ip, uint16_t port) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->udp_bind) return EMK_FD_INVALID;
    return n->udp_bind(ip, port);
}

int emk_resolve(const char *host, uint16_t port, struct sockaddr_in *addr) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->resolve) return -1;
    return n->resolve(host, port, addr);
}

emk_fd emk_tcp_connect_nb(const char *host, uint16_t port, int *immediate) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->tcp_connect) return EMK_FD_INVALID;
    return n->tcp_connect(host, port, immediate);
}

int emk_tcp_accept(emk_fd srv, emk_fd *out, char *ip, size_t iplen, uint16_t *port) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->tcp_accept) return -1;
    return n->tcp_accept(srv, out, ip, iplen, port);
}

int emk_socket_error(emk_fd fd) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->socket_error) return -1;
    return n->socket_error(fd);
}

int emk_send_nb(emk_fd fd, const uint8_t *buf, size_t len) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->send) return -1;
    return n->send(fd, buf, len);
}

int emk_recv_nb(emk_fd fd, uint8_t *buf, size_t cap) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->recv) return -1;
    return n->recv(fd, buf, cap);
}

int emk_sendto_nb(emk_fd fd, const uint8_t *buf, size_t len, const struct sockaddr_in *addr) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->sendto) return -1;
    return n->sendto(fd, buf, len, addr);
}

int emk_sendv_nb(emk_fd fd, const emk_io *io, int n) {
    const emk_net_ops *ops = emk_net();
    int sent = 0;
    if (!io || n <= 0) return 0;
    if (ops && ops->sendv) return ops->sendv(fd, io, n);
    if (!ops || !ops->send) return -1;
    for (int i = 0; i < n; i++) {
        size_t off = 0;
        if (!io[i].len) continue;
        if (!io[i].base) return -1;
        while (off < io[i].len) {
            size_t left = io[i].len - off;
            int r = ops->send(fd, io[i].base + off, left);
            if (r < 0) return sent > 0 ? sent : -1;
            if (r == 0) return sent;
            off += (size_t)r;
            sent += r;
            if ((size_t)r < left) return sent;
        }
    }
    return sent;
}

int emk_sendm_nb(emk_fd fd, const emk_dgram *pkts, int n, const struct sockaddr_in *addr) {
    const emk_net_ops *ops = emk_net();
    int sent = 0;
    if (!pkts || n <= 0) return 0;
    if (ops && ops->sendm) return ops->sendm(fd, pkts, n, addr);
    if (!ops || !ops->sendto) return -1;
    for (int i = 0; i < n; i++) {
        uint8_t tmp[1500];
        size_t len = 0;
        const uint8_t *ptr = NULL;
        if (pkts[i].nio <= 0) return sent > 0 ? sent : -1;
        if (pkts[i].nio == 1) {
            ptr = pkts[i].io[0].base;
            len = pkts[i].io[0].len;
        } else {
            for (int k = 0; k < pkts[i].nio; k++) {
                if (len + pkts[i].io[k].len > sizeof tmp) return sent > 0 ? sent : -1;
                if (pkts[i].io[k].len) {
                    memcpy(tmp + len, pkts[i].io[k].base, pkts[i].io[k].len);
                    len += pkts[i].io[k].len;
                }
            }
            ptr = tmp;
        }
        int r = ops->sendto(fd, ptr, len, addr);
        if (r < 0) return sent > 0 ? sent : -1;
        if (r == 0 || (size_t)r < len) return sent;
        sent++;
    }
    return sent;
}

int emk_recvfrom_nb(emk_fd fd, uint8_t *buf, size_t cap, struct sockaddr_in *addr) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->recvfrom) return -1;
    return n->recvfrom(fd, buf, cap, addr);
}

int emk_local_ipv4(char *out, size_t cap) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->local_ipv4) return -1;
    return n->local_ipv4(out, cap);
}

int emk_getpeername(emk_fd fd, struct sockaddr_in *addr) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->getpeername) return -1;
    return n->getpeername(fd, addr);
}

int emk_getsockname(emk_fd fd, struct sockaddr_in *addr) {
    const emk_net_ops *n = emk_net();
    if (!n || !n->getsockname) return -1;
    return n->getsockname(fd, addr);
}

int emk_net_wait(emk_fd *fds, int *events, int n, int timeout_ms) {
    const emk_net_ops *ops = emk_net();
    if (!ops || !ops->wait) return -1;
    return ops->wait(fds, events, n, timeout_ms);
}

int64_t emk_now_ms(void) {
    if (g_sys.now_ms) return g_sys.now_ms();
#ifdef _WIN32
    return (int64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

int emk_random(void *buf, size_t len) {
    if (g_sys.random) return g_sys.random(buf, len);
#ifdef _WIN32
    if (BCryptGenRandom(NULL, (PUCHAR)buf, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0)
        return 0;
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        size_t n = fread(buf, 1, len, f);
        fclose(f);
        if (n == len) return 0;
    }
#endif
    uint32_t x = (uint32_t)emk_now_ms() ^ 0xA5A5u;
    uint8_t *p = (uint8_t *)buf;
    for (size_t i = 0; i < len; i++) {
        x = x * 1664525u + 1013904223u;
        p[i] = (uint8_t)(x >> 16);
    }
    return 0;
}

uint32_t emk_rand_u32(void) {
    uint32_t v = 0;
    emk_random(&v, sizeof v);
    return v ? v : 1u;
}

void emk_rand_token(char *out, size_t nchars) {
    static const char *alphabet = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    for (size_t i = 0; i < nchars; i++) {
        uint8_t b;
        emk_random(&b, 1);
        out[i] = alphabet[b % 62];
    }
    out[nchars] = 0;
}

void emk_hex(const uint8_t *in, size_t n, char *out) {
    static const char *H = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i * 2] = H[in[i] >> 4];
        out[i * 2 + 1] = H[in[i] & 0x0f];
    }
    out[n * 2] = 0;
}

void emk_hex_colon(const uint8_t *in, size_t n, char *out, size_t cap) {
    static const char *H = "0123456789ABCDEF";
    size_t need = n * 3;
    if (cap < need) {
        if (cap) out[0] = 0;
        return;
    }
    for (size_t i = 0; i < n; i++) {
        out[i * 3] = H[in[i] >> 4];
        out[i * 3 + 1] = H[in[i] & 0x0f];
        out[i * 3 + 2] = (i + 1 == n) ? 0 : ':';
    }
}

void emk_strlcpy(char *dst, const char *src, size_t cap) {
    if (!cap) return;
    size_t i = 0;
    if (src) {
        for (; i + 1 < cap && src[i]; i++) dst[i] = src[i];
    }
    dst[i] = 0;
}

int emk_strcasecmp(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    for (;;) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb || ca == 0) return (int)ca - (int)cb;
    }
}

char *emk_trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = 0;
    return s;
}

int emk_name_ok(const char *name) {
    if (!name || !name[0] || strlen(name) >= EMK_NAME) return 0;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return 0;
    for (const char *p = name; *p; p++) {
        char c = *p;
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return 0;
    }
    return 1;
}

int emk_param_get(const char *s, const char *key, char *out, size_t cap) {
    if (!s || !key || !out || cap == 0) return -1;
    size_t klen = strlen(key);
    const char *p = s;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ';' || *p == ',') p++;
        int match = 1;
        for (size_t i = 0; i < klen; i++) {
            unsigned char ca = (unsigned char)p[i];
            unsigned char cb = (unsigned char)key[i];
            if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
            if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
            if (ca != cb) { match = 0; break; }
        }
        if (match && (p == s || p[-1] == ' ' || p[-1] == ';' || p[-1] == ',' || p[-1] == '\t')) {
            const char *v = p + klen;
            if (*v == '=') {
                v++;
                if (*v == '"') {
                    v++;
                    size_t n = 0;
                    while (*v && *v != '"' && n + 1 < cap) out[n++] = *v++;
                    out[n] = 0;
                    return 0;
                }
                size_t n = 0;
                while (*v && *v != ';' && *v != ',' && *v != ' ' && *v != '\t' && *v != '\r' && n + 1 < cap)
                    out[n++] = *v++;
                out[n] = 0;
                return 0;
            }
        }
        while (*p && *p != ' ' && *p != '\t' && *p != ';' && *p != ',') p++;
    }
    return -1;
}

static void default_log(int level, const char *msg, void *user) {
    static const char *name[] = {"ERR", "WRN", "INF", "DBG"};
    EMK_UNUSED(user);
    if (level < 0) level = 0;
    if (level > 3) level = 3;
    fprintf(stderr, "emk %s %s\n", name[level], msg);
}

void emk_log(emk_server *srv, int level, const char *fmt, ...) {
    if (srv && level > srv->log_level) return;
    char buf[640];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    emk_log_fn fn = (srv && srv->log_fn) ? srv->log_fn : default_log;
    void *user = srv ? srv->log_user : NULL;
    fn(level, buf, user);
}


int emk_send_timeout(emk_fd fd, const void *buf, size_t len, int timeout_ms) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    int64_t deadline = emk_now_ms() + timeout_ms;
    while (off < len) {
        int n = emk_send_nb(fd, p + off, len - off);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0) return -1;
        int wait = (int)(deadline - emk_now_ms());
        if (wait < 0) return -1;
        emk_fd one = fd;
        int ev = 2;
        if (emk_net_wait(&one, &ev, 1, wait) <= 0) return -1;
        if ((ev & 6) == 0) return -1;
    }
    return 0;
}

uint16_t emk_alloc_udp_port(emk_server *srv, emk_fd *out) {
    uint16_t minp = srv->cfg.rtp_port_min ? srv->cfg.rtp_port_min : 40000;
    uint16_t maxp = srv->cfg.rtp_port_max >= minp ? srv->cfg.rtp_port_max : minp;
    uint16_t p = srv->next_rtp_port;
    if (p < minp || p > maxp) p = minp;
    uint16_t start = p;
    do {
        emk_fd fd = emk_udp_bind(srv->bind_ip[0] ? srv->bind_ip : NULL, p);
        uint16_t next = (p >= maxp) ? minp : (uint16_t)(p + 1);
        srv->next_rtp_port = next;
        if (fd != EMK_FD_INVALID) {
            *out = fd;
            return p;
        }
        p = next;
    } while (p != start);
    return 0;
}

int emk_poll_add(emk_server *srv, emk_fd fd, int events, emk_io_fn fn, void *user) {
    for (int i = 0; i < EMK_MAX_POLL; i++) {
        if (!srv->polls[i].used) {
            srv->polls[i].used = 1;
            srv->polls[i].fd = fd;
            srv->polls[i].events = events;
            srv->polls[i].fn = fn;
            srv->polls[i].user = user;
            return i;
        }
    }
    return -1;
}

void emk_poll_del(emk_server *srv, int slot) {
    if (slot < 0 || slot >= EMK_MAX_POLL) return;
    srv->polls[slot].used = 0;
    srv->polls[slot].fd = EMK_FD_INVALID;
    srv->polls[slot].fn = NULL;
    srv->polls[slot].user = NULL;
}

void emk_poll_set(emk_server *srv, int slot, int events) {
    if (slot < 0 || slot >= EMK_MAX_POLL || !srv->polls[slot].used) return;
    srv->polls[slot].events = events;
}

int emk_timer_add(emk_server *srv, int64_t when_ms, int repeat_ms, emk_timer_fn fn, void *user) {
    for (int i = 0; i < EMK_MAX_TIMER; i++) {
        if (!srv->timers[i].used) {
            srv->timers[i].used = 1;
            srv->timers[i].when_ms = when_ms;
            srv->timers[i].repeat_ms = repeat_ms;
            srv->timers[i].fn = fn;
            srv->timers[i].user = user;
            return i;
        }
    }
    return -1;
}

void emk_timer_del(emk_server *srv, int id) {
    if (id < 0 || id >= EMK_MAX_TIMER) return;
    srv->timers[id].used = 0;
    srv->timers[id].fn = NULL;
}

static void timers_run(emk_server *srv) {
    int64_t now = emk_now_ms();
    for (int i = 0; i < EMK_MAX_TIMER; i++) {
        emk_timer *t = &srv->timers[i];
        if (!t->used || t->when_ms > now) continue;
        emk_timer_fn fn = t->fn;
        void *user = t->user;
        int rep = t->repeat_ms;
        if (rep > 0) t->when_ms = now + rep;
        else t->used = 0;
        if (fn) fn(srv, user);
    }
}

static int next_wait(emk_server *srv, int timeout_ms) {
    int64_t now = emk_now_ms();
    int wait = timeout_ms;
    for (int i = 0; i < EMK_MAX_TIMER; i++) {
        if (!srv->timers[i].used) continue;
        int64_t d = srv->timers[i].when_ms - now;
        if (d < 0) d = 0;
        if (wait < 0 || d < wait) wait = (int)d;
    }
    for (int i = 0; srv->streams && i < srv->nstreams; i++) {
        emk_stream *st = &srv->streams[i];
        if (!st->used) continue;
        if (st->no_viewer_armed && !st->no_viewer_fired && srv->on_no_viewer) {
            int64_t d = st->no_viewer_at - now;
            if (d < 0) d = 0;
            if (wait < 0 || d < wait) wait = (int)d;
        }
        int64_t rdead = emk_rec_stream_next_deadline(st);
        if (rdead > 0) {
            int64_t d = rdead - now;
            if (d < 0) d = 0;
            if (wait < 0 || d < wait) wait = (int)d;
        }
    }
    return wait;
}

int emk_lin_init(emk_lin *b, size_t cap) {
    memset(b, 0, sizeof *b);
    b->data = (uint8_t *)emk_malloc(cap);
    if (!b->data) return EMK_ERR_NOMEM;
    b->cap = cap;
    return EMK_OK;
}

void emk_lin_free(emk_lin *b) {
    emk_free(b->data);
    memset(b, 0, sizeof *b);
}

void emk_lin_consume(emk_lin *b, size_t n) {
    if (n > b->len) n = b->len;
    memmove(b->data, b->data + n, b->len - n);
    b->len -= n;
}

int emk_ring_init(emk_ring *b, size_t cap) {
    memset(b, 0, sizeof *b);
    if (cap < 1) return EMK_ERR_PARAM;
    b->data = (uint8_t *)emk_malloc(cap);
    if (!b->data) return EMK_ERR_NOMEM;
    b->cap = cap;
    return EMK_OK;
}

void emk_ring_free(emk_ring *b) {
    emk_free(b->data);
    memset(b, 0, sizeof *b);
}

size_t emk_ring_space(const emk_ring *b) { return b->cap - b->len; }

int emk_ring_write(emk_ring *b, const uint8_t *p, size_t n) {
    if (n > emk_ring_space(b)) return -1;
    size_t w = (b->r + b->len) % b->cap;
    size_t end = b->cap - w;
    if (n <= end) memcpy(b->data + w, p, n);
    else {
        memcpy(b->data + w, p, end);
        memcpy(b->data, p + end, n - end);
    }
    b->len += n;
    return 0;
}

void emk_ring_rollback(emk_ring *b, size_t old_len) {
    if (old_len > b->len) return;
    b->len = old_len;
}

int emk_ring_send(emk_ring *b, emk_fd fd) {
    while (b->len) {
        size_t chunk = b->cap - b->r;
        if (chunk > b->len) chunk = b->len;
        int n = emk_send_nb(fd, b->data + b->r, chunk);
        if (n < 0) return -1;
        if (n == 0) return 0;
        b->r = (b->r + (size_t)n) % b->cap;
        b->len -= (size_t)n;
    }
    return 1;
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int emk_b64_encode(const uint8_t *in, size_t len, char *out, size_t cap) {
    size_t need = ((len + 2) / 3) * 4 + 1;
    if (cap < need) return -1;
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        unsigned v = (unsigned)in[i] << 16;
        if (i + 1 < len) v |= (unsigned)in[i + 1] << 8;
        if (i + 2 < len) v |= in[i + 2];
        out[o++] = B64[(v >> 18) & 63];
        out[o++] = B64[(v >> 12) & 63];
        out[o++] = (i + 1 < len) ? B64[(v >> 6) & 63] : '=';
        out[o++] = (i + 2 < len) ? B64[v & 63] : '=';
    }
    out[o] = 0;
    return (int)o;
}

int emk_digest_response(const char *user, const char *realm, const char *pass,
                        const char *method, const char *uri, const char *nonce,
                        const char *qop, const char *nc, const char *cnonce,
                        char response_hex[33]) {
    char ha1[33], ha2[33], tmp[512];
    uint8_t raw[16];
    int n = snprintf(tmp, sizeof tmp, "%s:%s:%s", user ? user : "", realm ? realm : "", pass ? pass : "");
    if (n < 0 || (size_t)n >= sizeof tmp) return EMK_ERR_PARAM;
    emk_md5((const uint8_t *)tmp, (size_t)n, raw);
    emk_hex(raw, 16, ha1);
    n = snprintf(tmp, sizeof tmp, "%s:%s", method ? method : "", uri ? uri : "");
    if (n < 0 || (size_t)n >= sizeof tmp) return EMK_ERR_PARAM;
    emk_md5((const uint8_t *)tmp, (size_t)n, raw);
    emk_hex(raw, 16, ha2);
    if (qop && qop[0]) {
        n = snprintf(tmp, sizeof tmp, "%s:%s:%s:%s:%s:%s", ha1, nonce ? nonce : "",
                     nc ? nc : "", cnonce ? cnonce : "", qop, ha2);
    } else {
        n = snprintf(tmp, sizeof tmp, "%s:%s:%s", ha1, nonce ? nonce : "", ha2);
    }
    if (n < 0 || (size_t)n >= sizeof tmp) return EMK_ERR_PARAM;
    emk_md5((const uint8_t *)tmp, (size_t)n, raw);
    emk_hex(raw, 16, response_hex);
    return EMK_OK;
}

/* poll 入口放在 server.c，这里只提供计时辅助给它调用。 */
void emk_timers_run(emk_server *srv) { timers_run(srv); }
int emk_timers_wait(emk_server *srv, int timeout_ms) { return next_wait(srv, timeout_ms); }

int emk_server_poll_fds(emk_server *srv, int timeout_ms) {
    emk_fd fds[EMK_MAX_POLL];
    int ev[EMK_MAX_POLL];
    int map[EMK_MAX_POLL];
    int n = 0;
    for (int i = 0; i < EMK_MAX_POLL; i++) {
        if (!srv->polls[i].used) continue;
        fds[n] = srv->polls[i].fd;
        ev[n] = srv->polls[i].events;
        map[n] = i;
        n++;
    }
    int rc = emk_net_wait(fds, ev, n, timeout_ms < 0 ? -1 : timeout_ms);
    if (rc < 0) return EMK_ERR_IO;
    for (int i = 0; i < n; i++) {
        if (!ev[i]) continue;
        int slot = map[i];
        if (!srv->polls[slot].used || !srv->polls[slot].fn) continue;
        srv->polls[slot].fn(srv, slot);
    }
    return EMK_OK;
}
