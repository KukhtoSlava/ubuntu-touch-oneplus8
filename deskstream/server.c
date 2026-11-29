/*
 * Minimal HTTPS + WebSocket server on one epoll loop.
 *
 * Plain HTTP/1.1 requests are answered and the connection is closed
 * (Connection: close); only /ws stays open as a WebSocket (RFC 6455).
 * A second, plain-HTTP listener on 127.0.0.1 serves the phone's own UI
 * (/local/..., the application checks its bearer token).
 * Everything is non-blocking OpenSSL; output is buffered per client so a
 * slow viewer never blocks the loop (the application watches
 * server_client_pending() and drops video frames instead).
 */
#define _GNU_SOURCE
#include "server.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>

#define MAX_HTTP_REQUEST 8192
#define MAX_WS_MESSAGE 65536
#define MAX_STATIC_FILE (4 << 20)

enum watch_type { W_LISTEN, W_LISTEN_LOCAL, W_CLIENT, W_EXTERNAL };

struct watch {
    enum watch_type type;
    int fd;
    server_fd_cb cb;
    void *ctx;
    struct watch *next; /* external watches */
};

enum client_state { C_TLS, C_HTTP, C_WS, C_CLOSING };

struct buf {
    uint8_t *data;
    size_t len, off, cap;
};

struct client {
    struct watch w; /* first: epoll data points here */
    struct server *s;
    uint64_t id;
    SSL *ssl; /* NULL: plain local connection */
    int local;
    enum client_state state;
    struct buf in, out;
    uint32_t events;
    int ws_opened;
    char addr[64];
    void *data;
    struct client *next;
};

struct server {
    int ep;
    struct watch listen, listen_local;
    SSL_CTX *tls;
    char *www;
    const struct server_handlers *h;
    void *ctx;
    struct client *clients;
    struct watch *externals;
    /* Freed at the end of the epoll batch that may still point at them. */
    struct watch *dead_watches;
    struct client *dead_clients;
    uint64_t next_id;
    int quit;
};

static void client_free(struct client *c);
static void client_update_events(struct client *c);

/* --- buffers ----------------------------------------------------------- */

static int buf_reserve(struct buf *b, size_t extra)
{
    if (b->off && b->off == b->len)
        b->off = b->len = 0;
    if (b->len + extra <= b->cap)
        return 0;
    if (b->off) { /* compact first */
        memmove(b->data, b->data + b->off, b->len - b->off);
        b->len -= b->off;
        b->off = 0;
        if (b->len + extra <= b->cap)
            return 0;
    }
    size_t cap = b->cap ? b->cap : 4096;
    while (cap < b->len + extra)
        cap *= 2;
    uint8_t *d = realloc(b->data, cap);
    if (!d)
        return -1;
    b->data = d;
    b->cap = cap;
    return 0;
}

static int buf_append(struct buf *b, const void *data, size_t len)
{
    if (buf_reserve(b, len) < 0)
        return -1;
    memcpy(b->data + b->len, data, len);
    b->len += len;
    return 0;
}

static int buf_printf(struct buf *b, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
static int buf_printf(struct buf *b, const char *fmt, ...)
{
    char tmp[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(tmp))
        return -1;
    return buf_append(b, tmp, n);
}

/* --- low level I/O ----------------------------------------------------- */

/* > 0 bytes moved, 0 would block, < 0 connection gone. */
static int io_write(struct client *c, const void *data, size_t len)
{
    if (!c->ssl) {
        ssize_t n = write(c->w.fd, data, len);
        if (n >= 0)
            return n;
        return errno == EAGAIN || errno == EINTR ? 0 : -1;
    }
    int n = SSL_write(c->ssl, data, len);
    if (n > 0)
        return n;
    int err = SSL_get_error(c->ssl, n);
    return err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ ? 0 : -1;
}

static int io_read(struct client *c, void *data, size_t len)
{
    if (!c->ssl) {
        ssize_t n = read(c->w.fd, data, len);
        if (n > 0)
            return n;
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            return 0;
        return -1;
    }
    int n = SSL_read(c->ssl, data, len);
    if (n > 0)
        return n;
    int err = SSL_get_error(c->ssl, n);
    return err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ ? 0 : -1;
}

static void client_flush(struct client *c)
{
    while (c->out.len > c->out.off) {
        int n = io_write(c, c->out.data + c->out.off, c->out.len - c->out.off);
        if (n > 0) {
            c->out.off += n;
            continue;
        }
        if (n == 0)
            break;
        c->state = C_CLOSING;
        c->out.len = c->out.off = 0;
        return;
    }
    if (c->out.off == c->out.len)
        c->out.off = c->out.len = 0;
}

static void send_response(struct client *c, int code, const char *status,
                          const char *type, const char *extra_headers,
                          const void *body, size_t len)
{
    buf_printf(&c->out,
               "HTTP/1.1 %d %s\r\n"
               "Content-Type: %s\r\n"
               "Content-Length: %zu\r\n"
               "Cache-Control: no-store\r\n"
               "X-Content-Type-Options: nosniff\r\n"
               "X-Frame-Options: DENY\r\n"
               "Referrer-Policy: no-referrer\r\n"
               "Content-Security-Policy: default-src 'self'; img-src 'self' data:; "
               "connect-src 'self' wss:; frame-ancestors 'none'\r\n"
               "%s"
               "Connection: close\r\n\r\n",
               code, status, type, len, extra_headers ? extra_headers : "");
    if (len)
        buf_append(&c->out, body, len);
    c->state = C_CLOSING;
}

static void send_text(struct client *c, int code, const char *status,
                      const char *text)
{
    send_response(c, code, status, "text/plain; charset=utf-8", NULL, text,
                  strlen(text));
}

/* --- static files ------------------------------------------------------ */

static const char *content_type(const char *name)
{
    const char *ext = strrchr(name, '.');
    if (!ext)
        return "application/octet-stream";
    if (!strcmp(ext, ".html"))
        return "text/html; charset=utf-8";
    if (!strcmp(ext, ".js"))
        return "text/javascript; charset=utf-8";
    if (!strcmp(ext, ".css"))
        return "text/css; charset=utf-8";
    if (!strcmp(ext, ".svg"))
        return "image/svg+xml";
    if (!strcmp(ext, ".png"))
        return "image/png";
    if (!strcmp(ext, ".ico"))
        return "image/x-icon";
    if (!strcmp(ext, ".json") || !strcmp(ext, ".webmanifest"))
        return "application/json";
    return "application/octet-stream";
}

static void serve_static(struct client *c, const char *path)
{
    if (!strcmp(path, "/"))
        path = "/index.html";
    /* Flat directory, conservative names only: no traversal possible. */
    const char *name = path + 1;
    if (!*name || strlen(name) > 64)
        goto not_found;
    for (const char *p = name; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') ||
              *p == '.' || *p == '-' || *p == '_') || (p == name && *p == '.'))
            goto not_found;

    char full[512];
    snprintf(full, sizeof(full), "%s/%s", c->s->www, name);
    int fd = open(full, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        goto not_found;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > MAX_STATIC_FILE) {
        close(fd);
        goto not_found;
    }
    char *body = malloc(st.st_size + 1);
    ssize_t n = read(fd, body, st.st_size);
    close(fd);
    if (n != st.st_size) {
        free(body);
        goto not_found;
    }
    send_response(c, 200, "OK", content_type(name), NULL, body, n);
    free(body);
    return;

not_found:
    send_text(c, 404, "Not Found", "not found\n");
}

/* --- HTTP -------------------------------------------------------------- */

struct request {
    char method[8];
    char path[256];
    const char *query;
    const char *headers; /* raw header block */
    size_t header_len;
    const uint8_t *body;
    size_t body_len;
};

/* Value of a header (case-insensitive name) copied into out. */
static int header(const struct request *r, const char *name, char *out,
                  size_t n)
{
    size_t nl = strlen(name);
    const char *p = r->headers, *end = r->headers + r->header_len;
    while (p < end) {
        const char *eol = memmem(p, end - p, "\r\n", 2);
        if (!eol)
            eol = end;
        if ((size_t)(eol - p) > nl && p[nl] == ':' && !strncasecmp(p, name, nl)) {
            const char *v = p + nl + 1;
            while (v < eol && (*v == ' ' || *v == '\t'))
                v++;
            size_t len = eol - v;
            if (len >= n)
                len = n - 1;
            memcpy(out, v, len);
            out[len] = 0;
            return 1;
        }
        p = eol + 2;
    }
    return 0;
}

static int session_cookie(const struct request *r, char *token, size_t n)
{
    char cookie[1024];
    if (!header(r, "Cookie", cookie, sizeof(cookie)))
        return 0;
    for (char *p = cookie; p && *p;) {
        while (*p == ' ')
            p++;
        if (!strncmp(p, "ds=", 3)) {
            p += 3;
            size_t len = strcspn(p, ";");
            if (len >= n)
                return 0;
            memcpy(token, p, len);
            token[len] = 0;
            return 1;
        }
        p = strchr(p, ';');
        if (p)
            p++;
    }
    return 0;
}

/* Cross-site WebSocket hijacking: the page must come from us. */
static int same_origin(const struct request *r)
{
    char origin[256], host[256], want[300];
    if (!header(r, "Origin", origin, sizeof(origin)) ||
        !header(r, "Host", host, sizeof(host)))
        return 0;
    snprintf(want, sizeof(want), "https://%s", host);
    return !strcmp(origin, want);
}

static void ws_accept(struct client *c, const struct request *r)
{
    char key[128], upgrade[64];
    if (!header(r, "Upgrade", upgrade, sizeof(upgrade)) ||
        strcasecmp(upgrade, "websocket") ||
        !header(r, "Sec-WebSocket-Key", key, sizeof(key))) {
        send_text(c, 400, "Bad Request", "websocket upgrade expected\n");
        return;
    }
    if (!same_origin(r)) {
        send_text(c, 403, "Forbidden", "origin mismatch\n");
        return;
    }
    char token[128];
    if (!session_cookie(r, token, sizeof(token)) ||
        !c->s->h->ws_allowed(c->s->ctx, token)) {
        send_text(c, 401, "Unauthorized", "login required\n");
        return;
    }

    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    char cat[256];
    snprintf(cat, sizeof(cat), "%s%s", key, guid);
    unsigned char sha[SHA_DIGEST_LENGTH];
    SHA1((const unsigned char *)cat, strlen(cat), sha);
    unsigned char accept[64];
    EVP_EncodeBlock(accept, sha, sizeof(sha));

    buf_printf(&c->out,
               "HTTP/1.1 101 Switching Protocols\r\n"
               "Upgrade: websocket\r\n"
               "Connection: Upgrade\r\n"
               "Sec-WebSocket-Accept: %s\r\n\r\n",
               accept);
    c->state = C_WS;
    c->ws_opened = 1;
    /* Small frames (input acks, keyframe requests) should not wait. */
    int one = 1;
    setsockopt(c->w.fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    c->s->h->ws_open(c->s->ctx, c);
}

static void handle_request(struct client *c, const struct request *r)
{
    struct http_request hr = { .method = r->method, .path = r->path,
                               .query = r->query, .body = r->body,
                               .body_len = r->body_len, .local = c->local };
    char token[128] = "", bearer[128] = "", ua[256] = "";
    session_cookie(r, token, sizeof(token));
    char auth[160];
    if (header(r, "Authorization", auth, sizeof(auth)) &&
        !strncmp(auth, "Bearer ", 7))
        snprintf(bearer, sizeof(bearer), "%s", auth + 7);
    header(r, "User-Agent", ua, sizeof(ua));
    hr.cookie_token = token;
    hr.bearer = bearer;
    hr.user_agent = ua;

    if (c->local) {
        if (!strncmp(r->path, "/local/", 7))
            c->s->h->request(c->s->ctx, c, &hr);
        else
            send_text(c, 404, "Not Found", "not found\n");
    } else if (!strcmp(r->method, "GET") && !strcmp(r->path, "/ws")) {
        ws_accept(c, r);
    } else if (!strncmp(r->path, "/api/", 5)) {
        c->s->h->request(c->s->ctx, c, &hr);
    } else if (!strcmp(r->method, "GET")) {
        serve_static(c, r->path);
    } else {
        send_text(c, 405, "Method Not Allowed", "method not allowed\n");
    }
}

static void process_http(struct client *c)
{
    uint8_t *data = c->in.data + c->in.off;
    size_t len = c->in.len - c->in.off;
    uint8_t *end = memmem(data, len, "\r\n\r\n", 4);
    if (!end) {
        if (len > MAX_HTTP_REQUEST)
            send_text(c, 431, "Request Header Fields Too Large", "too large\n");
        return;
    }
    struct request r = { 0 };
    char *line_end = memmem(data, end - data + 2, "\r\n", 2);
    char line[300];
    size_t ll = (uint8_t *)line_end - data;
    if (ll >= sizeof(line)) {
        send_text(c, 414, "URI Too Long", "too long\n");
        return;
    }
    memcpy(line, data, ll);
    line[ll] = 0;
    if (sscanf(line, "%7s %255s", r.method, r.path) != 2) {
        send_text(c, 400, "Bad Request", "bad request\n");
        return;
    }
    char *q = strchr(r.path, '?');
    r.query = "";
    if (q) {
        *q = 0;
        r.query = q + 1;
    }
    r.headers = line_end + 2;
    r.header_len = (const char *)end + 2 - r.headers;

    size_t body_len = 0;
    char cl[32];
    if (header(&r, "Content-Length", cl, sizeof(cl))) {
        body_len = strtoul(cl, NULL, 10);
        if (body_len > 1024) {
            send_text(c, 413, "Payload Too Large", "too large\n");
            return;
        }
    }
    size_t total = (end + 4 - data) + body_len;
    if (len < total)
        return; /* body not complete yet */
    r.body = end + 4;
    r.body_len = body_len;
    handle_request(c, &r);
    c->in.off += total;
}

/* --- WebSocket ----------------------------------------------------------- */

static int ws_frame(struct client *c, int opcode, const void *data, size_t len)
{
    uint8_t hdr[10];
    size_t hl;
    hdr[0] = 0x80 | opcode;
    if (len < 126) {
        hdr[1] = len;
        hl = 2;
    } else if (len < 65536) {
        hdr[1] = 126;
        hdr[2] = len >> 8;
        hdr[3] = len;
        hl = 4;
    } else {
        hdr[1] = 127;
        for (int i = 0; i < 8; i++)
            hdr[2 + i] = (uint64_t)len >> (56 - 8 * i);
        hl = 10;
    }
    if (buf_append(&c->out, hdr, hl) < 0 || buf_append(&c->out, data, len) < 0)
        return -1;
    return 0;
}

static void process_ws(struct client *c)
{
    for (;;) {
        uint8_t *d = c->in.data + c->in.off;
        size_t len = c->in.len - c->in.off;
        if (len < 2)
            return;
        int fin = d[0] & 0x80, opcode = d[0] & 0x0f;
        int masked = d[1] & 0x80;
        uint64_t plen = d[1] & 0x7f;
        size_t hl = 2;
        if (plen == 126) {
            if (len < 4)
                return;
            plen = (d[2] << 8) | d[3];
            hl = 4;
        } else if (plen == 127) {
            if (len < 10)
                return;
            plen = 0;
            for (int i = 0; i < 8; i++)
                plen = (plen << 8) | d[2 + i];
            hl = 10;
        }
        if (!masked || plen > MAX_WS_MESSAGE || !fin) {
            /* Clients must mask; we never need big or fragmented messages. */
            c->state = C_CLOSING;
            return;
        }
        if (len < hl + 4 + plen)
            return;
        uint8_t *mask = d + hl, *payload = d + hl + 4;
        for (uint64_t i = 0; i < plen; i++)
            payload[i] ^= mask[i & 3];
        c->in.off += hl + 4 + plen;

        switch (opcode) {
        case 0x1:
        case 0x2:
            c->s->h->ws_message(c->s->ctx, c, opcode == 1, payload, plen);
            break;
        case 0x8:
            ws_frame(c, 0x8, payload, plen < 2 ? plen : 2);
            c->state = C_CLOSING;
            return;
        case 0x9:
            ws_frame(c, 0xA, payload, plen);
            break;
        default:
            break;
        }
        if (c->state != C_WS)
            return;
    }
}

/* --- client events ------------------------------------------------------ */

static void client_read(struct client *c)
{
    for (;;) {
        if (buf_reserve(&c->in, 16384) < 0) {
            c->state = C_CLOSING;
            return;
        }
        int n = io_read(c, c->in.data + c->in.len, 16384);
        if (n > 0) {
            c->in.len += n;
            if (c->state == C_HTTP)
                process_http(c);
            else if (c->state == C_WS)
                process_ws(c);
            if (c->state == C_CLOSING)
                return;
            continue;
        }
        if (n == 0)
            return;
        c->state = C_CLOSING;
        c->out.len = c->out.off = 0; /* peer is gone */
        return;
    }
}

static void client_event(struct client *c, uint32_t events)
{
    if (events & (EPOLLHUP | EPOLLERR)) {
        client_free(c);
        return;
    }
    if (c->state == C_TLS) {
        int r = SSL_accept(c->ssl);
        if (r == 1) {
            c->state = C_HTTP;
        } else {
            int err = SSL_get_error(c->ssl, r);
            if (err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) {
                client_free(c);
                return;
            }
        }
    }
    if (c->state == C_HTTP || c->state == C_WS)
        client_read(c);
    client_flush(c);
    if (c->state == C_CLOSING && c->out.len == c->out.off) {
        client_free(c);
        return;
    }
    client_update_events(c);
}

static void client_update_events(struct client *c)
{
    uint32_t ev = EPOLLIN | EPOLLRDHUP;
    /* A closing client with nothing left to send also waits for EPOLLOUT,
     * which fires at once and lets the loop free it. */
    if (c->out.len > c->out.off || c->state == C_CLOSING ||
        (c->state == C_TLS && c->ssl && SSL_want_write(c->ssl)))
        ev |= EPOLLOUT;
    if (ev != c->events) {
        struct epoll_event e = { .events = ev, .data.ptr = &c->w };
        epoll_ctl(c->s->ep, EPOLL_CTL_MOD, c->w.fd, &e);
        c->events = ev;
    }
}

static void client_free(struct client *c)
{
    struct server *s = c->s;
    for (struct client **p = &s->clients; *p; p = &(*p)->next)
        if (*p == c) {
            *p = c->next;
            break;
        }
    if (c->ws_opened)
        s->h->ws_close(s->ctx, c);
    epoll_ctl(s->ep, EPOLL_CTL_DEL, c->w.fd, NULL);
    if (c->ssl)
        SSL_free(c->ssl);
    close(c->w.fd);
    c->w.fd = -1;
    free(c->in.data);
    free(c->out.data);
    c->in.data = c->out.data = NULL;
    c->next = s->dead_clients;
    s->dead_clients = c;
}

static void accept_clients(struct server *s, int local)
{
    for (;;) {
        struct sockaddr_in6 sa;
        socklen_t sl = sizeof(sa);
        int fd = accept4(local ? s->listen_local.fd : s->listen.fd,
                         (struct sockaddr *)&sa, &sl, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0)
            return;
        struct client *c = calloc(1, sizeof(*c));
        c->w.type = W_CLIENT;
        c->w.fd = fd;
        c->s = s;
        c->id = ++s->next_id;
        c->local = local;
        if (local) {
            c->state = C_HTTP;
        } else {
            c->ssl = SSL_new(s->tls);
            SSL_set_fd(c->ssl, fd);
            SSL_set_mode(c->ssl, SSL_MODE_ENABLE_PARTIAL_WRITE |
                                 SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
        }
        char ip[INET6_ADDRSTRLEN] = "?";
        if (local)
            snprintf(ip, sizeof(ip), "127.0.0.1");
        else
            inet_ntop(AF_INET6, &sa.sin6_addr, ip, sizeof(ip));
        if (!strncmp(ip, "::ffff:", 7))
            memmove(ip, ip + 7, strlen(ip + 7) + 1);
        snprintf(c->addr, sizeof(c->addr), "%s", ip);
        c->events = EPOLLIN | EPOLLRDHUP;
        struct epoll_event e = { .events = c->events, .data.ptr = &c->w };
        epoll_ctl(s->ep, EPOLL_CTL_ADD, fd, &e);
        c->next = s->clients;
        s->clients = c;
    }
}

/* --- public API ---------------------------------------------------------- */

struct server *server_new(int port, const char *cert, const char *key,
                          const char *www, const struct server_handlers *h,
                          void *ctx)
{
    struct server *s = calloc(1, sizeof(*s));
    s->h = h;
    s->ctx = ctx;
    s->www = strdup(www);
    s->ep = epoll_create1(EPOLL_CLOEXEC);

    s->tls = SSL_CTX_new(TLS_server_method());
    SSL_CTX_set_min_proto_version(s->tls, TLS1_2_VERSION);
    if (SSL_CTX_use_certificate_chain_file(s->tls, cert) != 1 ||
        SSL_CTX_use_PrivateKey_file(s->tls, key, SSL_FILETYPE_PEM) != 1) {
        ERR_print_errors_fp(stderr);
        return NULL;
    }

    int fd = socket(AF_INET6, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    int one = 1, zero = 0;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof(zero));
    struct sockaddr_in6 sa = { .sin6_family = AF_INET6, .sin6_port = htons(port),
                               .sin6_addr = in6addr_any };
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0 || listen(fd, 16) < 0) {
        fprintf(stderr, "server: port %d: %s\n", port, strerror(errno));
        return NULL;
    }
    s->listen.type = W_LISTEN;
    s->listen.fd = fd;
    struct epoll_event e = { .events = EPOLLIN, .data.ptr = &s->listen };
    epoll_ctl(s->ep, EPOLL_CTL_ADD, fd, &e);
    return s;
}

int server_watch(struct server *s, int fd, uint32_t events, server_fd_cb cb,
                 void *ctx)
{
    struct watch *w = calloc(1, sizeof(*w));
    w->type = W_EXTERNAL;
    w->fd = fd;
    w->cb = cb;
    w->ctx = ctx;
    struct epoll_event e = { .events = events, .data.ptr = w };
    if (epoll_ctl(s->ep, EPOLL_CTL_ADD, fd, &e) < 0) {
        free(w);
        return -1;
    }
    w->next = s->externals;
    s->externals = w;
    return 0;
}

void server_unwatch(struct server *s, int fd)
{
    for (struct watch **p = &s->externals; *p; p = &(*p)->next)
        if ((*p)->fd == fd) {
            struct watch *w = *p;
            *p = w->next;
            epoll_ctl(s->ep, EPOLL_CTL_DEL, fd, NULL);
            /* The loop may still hold this pointer for the current batch;
             * neutralise instead of freeing right away. */
            w->cb = NULL;
            w->next = s->dead_watches;
            s->dead_watches = w;
            return;
        }
}

void server_run(struct server *s)
{
    while (!s->quit) {
        struct epoll_event ev[32];
        int n = epoll_wait(s->ep, ev, 32, -1);
        for (int i = 0; i < n && !s->quit; i++) {
            struct watch *w = ev[i].data.ptr;
            /* A callback earlier in this batch may have removed this fd. */
            int alive = 0;
            if (w == &s->listen || w == &s->listen_local) {
                alive = 1;
            } else {
                for (struct client *c = s->clients; c && !alive; c = c->next)
                    alive = &c->w == w;
                for (struct watch *x = s->externals; x && !alive; x = x->next)
                    alive = x == w;
            }
            if (!alive)
                continue;
            if (w->type == W_LISTEN || w->type == W_LISTEN_LOCAL)
                accept_clients(s, w->type == W_LISTEN_LOCAL);
            else if (w->type == W_CLIENT)
                client_event((struct client *)w, ev[i].events);
            else if (w->cb)
                w->cb(w->ctx, ev[i].events);
        }
        while (s->dead_watches) {
            struct watch *w = s->dead_watches;
            s->dead_watches = w->next;
            free(w);
        }
        while (s->dead_clients) {
            struct client *c = s->dead_clients;
            s->dead_clients = c->next;
            free(c);
        }
    }
}

void server_quit(struct server *s)
{
    s->quit = 1;
}

void server_respond(struct client *c, int code, const char *status,
                    const char *type, const char *extra_headers,
                    const void *body, size_t len)
{
    send_response(c, code, status, type, extra_headers, body, len);
    client_flush(c);
    client_update_events(c);
}

int server_listen_local(struct server *s, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(port),
                              .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0 || listen(fd, 8) < 0) {
        fprintf(stderr, "server: local port %d: %s\n", port, strerror(errno));
        close(fd);
        return -1;
    }
    s->listen_local.type = W_LISTEN_LOCAL;
    s->listen_local.fd = fd;
    struct epoll_event e = { .events = EPOLLIN, .data.ptr = &s->listen_local };
    return epoll_ctl(s->ep, EPOLL_CTL_ADD, fd, &e);
}

int server_ws_send(struct client *c, int text, const void *data, size_t len)
{
    if (c->state != C_WS)
        return -1;
    if (ws_frame(c, text ? 0x1 : 0x2, data, len) < 0)
        return -1;
    client_flush(c);
    client_update_events(c);
    return 0;
}

size_t server_client_pending(struct client *c)
{
    return c->out.len - c->out.off;
}

void server_client_abort(struct client *c)
{
    /* Whatever is queued (video, maybe a half-sent frame) is dropped: the
     * peer gets a plain disconnect now instead of after the backlog. */
    c->out.len = c->out.off = 0;
    c->state = C_CLOSING;
    client_update_events(c);
}

void server_client_close(struct client *c)
{
    if (c->state == C_WS)
        ws_frame(c, 0x8, "\x03\xe8", 2);
    c->state = C_CLOSING;
    client_flush(c);
    client_update_events(c);
}

const char *server_client_addr(struct client *c)
{
    return c->addr;
}

void *server_client_data(struct client *c)
{
    return c->data;
}

void server_client_set_data(struct client *c, void *data)
{
    c->data = data;
}
