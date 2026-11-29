/*
 * deskshell client: frames from the desktop compositor through shared
 * memory, input back to it. See ../deskshell/protocol.h.
 */
#define _GNU_SOURCE
#include "dshell.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "../deskshell/protocol.h"

struct dshell {
    int fd;
    int width, height, stride, slots, format;
    size_t slot_size;
    uint8_t *map;
    size_t map_len;
    uint8_t in[DS_MAX_MSG + 4];
    size_t in_len;
    int pending_fd; /* from SCM_RIGHTS, until its BUFFERS message is whole */
    char *cursor;   /* last DS_CURSOR, until taken */
    char *clip;     /* last DS_CLIPBOARD_CHANGED, until taken */
    void (*audio_cb)(void *ctx, const uint8_t *packet, size_t len);
    void *audio_ctx;
    size_t clip_len;
    int broken;     /* a message could not be sent: the stream is out of step */
};

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000ll + ts.tv_nsec / 1000000;
}

/* Sends all of buf; waits up to timeout_ms for room. */
static int send_all(int fd, const uint8_t *buf, size_t len, int timeout_ms)
{
    int64_t end = now_ms() + timeout_ms;
    while (len) {
        ssize_t n = send(fd, buf, len, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) {
            buf += n;
            len -= n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && errno != EAGAIN)
            return -1;
        int left = (int)(end - now_ms());
        struct pollfd p = { .fd = fd, .events = POLLOUT };
        if (left <= 0 || poll(&p, 1, left) <= 0)
            return -1;
    }
    return 0;
}

/* Pointer motion may be dropped when the shell is busy (the next one
 * supersedes it); everything else must arrive (a lost slot release would
 * starve the stream for good), so it waits a little (50 ms: a local socket,
 * and this blocks the streamer's event loop) for room and otherwise marks
 * the connection broken; the caller checks dshell_broken() and restarts. */
static void put(struct dshell *d, uint8_t type, const void *p, uint32_t len)
{
    uint8_t small[64], *m = small;
    uint32_t l = len + 1;
    if (!d || d->fd < 0 || d->broken || l > DS_MAX_MSG)
        return;
    if (5 + len > sizeof(small) && !(m = malloc(5 + len)))
        return;
    memcpy(m, &l, 4);
    m[4] = type;
    if (len)
        memcpy(m + 5, p, len);
    int ok = 0;
    if (type == DS_MOVE) {
        ssize_t n = send(d->fd, m, 5 + len, MSG_NOSIGNAL | MSG_DONTWAIT);
        ok = n == (ssize_t)(5 + len) || (n < 0 && errno == EAGAIN) ||
             (n > 0 && send_all(d->fd, m + n, 5 + len - n, 50) == 0);
    } else {
        ok = send_all(d->fd, m, 5 + len, 50) == 0;
    }
    if (m != small)
        free(m);
    if (ok)
        return;
    fprintf(stderr, "dshell: the desktop is not taking messages\n");
    d->broken = 1;
}

static void map_buffers(struct dshell *d, const uint8_t *p, size_t n, int fd)
{
    if (n < 9 || fd < 0) {
        if (fd >= 0)
            close(fd);
        d->broken = 1;
        return;
    }
    if (d->map)
        munmap(d->map, d->map_len);
    uint16_t w, h;
    uint32_t stride;
    memcpy(&w, p, 2);
    memcpy(&h, p + 2, 2);
    memcpy(&stride, p + 4, 4);
    d->width = w;
    d->height = h;
    d->stride = stride;
    d->slots = p[8];
    d->format = n >= 10 ? p[9] : DS_FMT_RGBX;
    d->slot_size = (size_t)stride * h;
    if (d->format == DS_FMT_NV12)
        d->slot_size = d->slot_size * 3 / 2;
    d->map_len = d->slot_size * d->slots;
    d->map = mmap(NULL, d->map_len, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (d->map == MAP_FAILED) {
        d->map = NULL;
        d->slots = 0;
    }
}

int dshell_read(struct dshell *d, void (*cb)(void *ctx, int slot), void *ctx)
{
    for (;;) {
        if (d->broken)
            return -1;
        char cbuf[CMSG_SPACE(sizeof(int))];
        struct iovec iov = { d->in + d->in_len, sizeof(d->in) - d->in_len };
        struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1,
                            .msg_control = cbuf, .msg_controllen = sizeof(cbuf) };
        ssize_t n = recvmsg(d->fd, &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
        if (n == 0)
            return -1;
        if (n < 0)
            return errno == EAGAIN || errno == EINTR ? 0 : -1;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
                /* Its BUFFERS message may still be incomplete: keep it. */
                if (d->pending_fd >= 0)
                    close(d->pending_fd);
                memcpy(&d->pending_fd, CMSG_DATA(c), sizeof(int));
            }
        d->in_len += n;
        size_t off = 0;
        while (d->in_len - off >= 5) {
            uint32_t len;
            memcpy(&len, d->in + off, 4);
            if (len < 1 || len > DS_MAX_MSG)
                return -1;
            if (d->in_len - off < 4 + len)
                break;
            const uint8_t *msg = d->in + off + 4;
            if (msg[0] == DS_BUFFERS) {
                map_buffers(d, msg + 1, len - 1, d->pending_fd);
                d->pending_fd = -1;
            } else if (msg[0] == DS_FRAME && len >= 2 && msg[1] < d->slots && d->map) {
                cb(ctx, msg[1]);
            } else if (msg[0] == DS_CURSOR) {
                free(d->cursor);
                d->cursor = strndup((const char *)msg + 1, len - 1);
            } else if (msg[0] == DS_AUDIO) {
                if (d->audio_cb && len > 1)
                    d->audio_cb(d->audio_ctx, msg + 1, len - 1);
            } else if (msg[0] == DS_CLIPBOARD_CHANGED) {
                free(d->clip);
                d->clip_len = len - 1;
                if ((d->clip = malloc(len)))
                    memcpy(d->clip, msg + 1, len - 1);
            }
            off += 4 + len;
        }
        memmove(d->in, d->in + off, d->in_len - off);
        d->in_len -= off;
    }
}

static void no_frame(void *ctx, int slot)
{
    struct dshell *d = ctx;
    dshell_release(d, slot);
}

struct dshell *dshell_open(const char *path, int width, int height, int fps,
                           int timeout_ms)
{
    struct dshell *d = calloc(1, sizeof(*d));
    if (!d)
        return NULL;
    d->pending_fd = -1;
    d->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", path);
    if (d->fd < 0 || connect(d->fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        fprintf(stderr, "dshell: %s: %s\n", path, strerror(errno));
        dshell_close(d);
        return NULL;
    }
    uint8_t hello[5] = { width & 0xff, width >> 8, height & 0xff, height >> 8,
                         (uint8_t)fps };
    put(d, DS_HELLO, hello, sizeof(hello));
    int64_t end = now_ms() + timeout_ms;
    while (!d->map) {
        int left = (int)(end - now_ms());
        struct pollfd p = { .fd = d->fd, .events = POLLIN };
        if (left <= 0 || poll(&p, 1, left) <= 0 || dshell_read(d, no_frame, d) < 0) {
            fprintf(stderr, "dshell: no frame buffers from the desktop\n");
            dshell_close(d);
            return NULL;
        }
    }
    return d;
}

void dshell_close(struct dshell *d)
{
    if (!d)
        return;
    if (d->fd >= 0) {
        put(d, DS_BYE, NULL, 0);
        close(d->fd);
    }
    if (d->pending_fd >= 0)
        close(d->pending_fd);
    free(d->cursor);
    free(d->clip);
    if (d->map)
        munmap(d->map, d->map_len);
    free(d);
}

int dshell_fd(struct dshell *d) { return d->fd; }

int dshell_broken(struct dshell *d) { return d->broken; }

void dshell_size(struct dshell *d, int *width, int *height)
{
    *width = d->width;
    *height = d->height;
}

int dshell_format(struct dshell *d) { return d->format; }

void dshell_planes(struct dshell *d, int slot, const uint8_t **y, const uint8_t **uv,
                   int *stride)
{
    *y = d->map + (size_t)slot * d->slot_size;
    *uv = *y + (size_t)d->stride * d->height;
    *stride = d->stride;
}

const uint8_t *dshell_frame(struct dshell *d, int slot, int *stride)
{
    const uint8_t *base = d->map + (size_t)slot * d->slot_size;
    *stride = -d->stride;
    return base + (size_t)(d->height - 1) * d->stride;
}

void dshell_release(struct dshell *d, int slot)
{
    uint8_t s = slot;
    put(d, DS_RELEASE, &s, 1);
}

void dshell_redraw(struct dshell *d) { put(d, DS_REDRAW, NULL, 0); }

const char *dshell_take_cursor(struct dshell *d)
{
    static char *taken;
    if (!d->cursor)
        return NULL;
    free(taken);
    taken = d->cursor;
    d->cursor = NULL;
    return taken;
}

const char *dshell_take_clipboard(struct dshell *d, size_t *len)
{
    static char *taken;
    if (!d->clip)
        return NULL;
    free(taken);
    taken = d->clip;
    *len = d->clip_len;
    d->clip = NULL;
    return taken;
}

void dshell_on_audio(struct dshell *d,
                     void (*cb)(void *ctx, const uint8_t *packet, size_t len), void *ctx)
{
    d->audio_cb = cb;
    d->audio_ctx = ctx;
}

void dshell_clipboard(struct dshell *d, const void *text, size_t len)
{
    if (len < DS_MAX_MSG)
        put(d, DS_CLIPBOARD, text, len);
}

void dshell_move(struct dshell *d, int x, int y)
{
    int16_t p[2] = { x, y };
    put(d, DS_MOVE, p, 4);
}

void dshell_button(struct dshell *d, int button, int pressed)
{
    uint8_t p[2] = { button, pressed };
    put(d, DS_BUTTON, p, 2);
}

void dshell_wheel(struct dshell *d, int dx, int dy)
{
    int8_t p[2] = { dx, dy };
    put(d, DS_WHEEL, p, 2);
}

void dshell_launch(struct dshell *d, const char *app_id)
{
    size_t n = strlen(app_id);
    if (n <= 58)
        put(d, DS_LAUNCH, app_id, n);
}

void dshell_key(struct dshell *d, int code, int pressed)
{
    uint8_t p[3] = { code & 0xff, code >> 8, pressed };
    put(d, DS_KEY, p, 3);
}
