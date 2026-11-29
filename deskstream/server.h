/* Minimal HTTPS + WebSocket server on one epoll loop (OpenSSL, non-blocking). */
#ifndef DESKSTREAM_SERVER_H
#define DESKSTREAM_SERVER_H

#include <stddef.h>
#include <stdint.h>

struct server;
struct client;

struct http_request {
    const char *method, *path, *query;
    const uint8_t *body;
    size_t body_len;
    const char *cookie_token; /* "ds" cookie, "" if none */
    const char *bearer;       /* Authorization: Bearer, "" if none */
    const char *user_agent;
    int local;                /* came in on the 127.0.0.1 listener */
};

struct server_handlers {
    /* /api/... on the HTTPS port, /local/... on the local one. Answer with
     * server_respond() before returning. */
    void (*request)(void *ctx, struct client *c, const struct http_request *r);
    /* May this device token (from the "ds" cookie) open the stream? */
    int (*ws_allowed)(void *ctx, const char *token);
    /* An allowed WebSocket was opened / got a message / went away. */
    void (*ws_open)(void *ctx, struct client *c);
    void (*ws_message)(void *ctx, struct client *c, int text,
                       const uint8_t *data, size_t len);
    void (*ws_close)(void *ctx, struct client *c);
};

struct server *server_new(int port, const char *cert, const char *key,
                          const char *www, const struct server_handlers *h,
                          void *ctx);
/* Runs until server_quit(). */
void server_run(struct server *s);
void server_quit(struct server *s);

/* Other fds on the same loop (timers, the encoder, signals...). */
typedef void (*server_fd_cb)(void *ctx, uint32_t events);
int server_watch(struct server *s, int fd, uint32_t events, server_fd_cb cb,
                 void *ctx);
void server_unwatch(struct server *s, int fd);

/* Plain HTTP API for the phone's own UI on 127.0.0.1:port. */
int server_listen_local(struct server *s, int port);

void server_respond(struct client *c, int code, const char *status,
                    const char *type, const char *extra_headers,
                    const void *body, size_t len);

int server_ws_send(struct client *c, int text, const void *data, size_t len);
/* Bytes queued for this client and not yet taken by the kernel. */
size_t server_client_pending(struct client *c);
void server_client_close(struct client *c);
/* Close at once, dropping anything still queued for the peer. */
void server_client_abort(struct client *c);
const char *server_client_addr(struct client *c);
/* Per-client slot for the application. */
void *server_client_data(struct client *c);
void server_client_set_data(struct client *c, void *data);

#endif
