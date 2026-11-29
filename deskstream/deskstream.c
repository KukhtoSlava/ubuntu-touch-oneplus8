/*
 * deskstream: the phone's desktop for a PC, in a browser.
 *
 * Serves the web client over HTTPS. A browser is trusted after the phone's
 * user allows it (pairing.c).
 *
 * The desktop itself is deskshell, a Wayland compositor of its own (the
 * phone's shell never sees it). While somebody watches, its frames come
 * through shared memory, are converted to NV12, encoded to H.264 on the
 * Venus hardware encoder and sent to every viewer over a WebSocket; their
 * mouse and keyboard go back to deskshell. With no viewer nothing runs but
 * the idle socket, and the desktop does not draw.
 *
 * The phone's own UI (System Settings) uses a plain HTTP API on
 * 127.0.0.1:8444 with the bearer token from /run/deskstream/ui-token,
 * readable by the phone user only.
 *
 * Runs as root (encoder, USB mode, pairing). Environment:
 *   DESKSTREAM_PORT (8443), DESKSTREAM_FPS (60), DESKSTREAM_KBPS (12000),
 *   DESKSTREAM_SIZE (1920x1080: asked of the desktop, which may pick
 *   another), DESKSTREAM_USER (phablet),
 *   DESKSTREAM_DESKTOP (/run/user/<uid>/deskshell-control),
 *   DESKSTREAM_WWW (/usr/share/deskstream/www),
 *   DESKSTREAM_STATE (/userdata/system-data/var/lib/deskstream: /var/lib is
 *   read-only on Ubuntu Touch).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <pwd.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/random.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>

#include "pairing.h"
#include "usbmode.h"
#include "convert.h"
#include "dshell.h"
#include "power.h"
#include "../deskshell/protocol.h"
#include "server.h"
#include "venc.h"

#define MAX_VIEWERS 4
/* A viewer with more than this queued gets no more video until it has
 * drained and a keyframe comes. */
#define MAX_PENDING (3 << 20)

enum { MSG_MOVE = 1, MSG_BUTTON = 2, MSG_WHEEL = 3, MSG_KEY = 4,
       MSG_KEYFRAME = 5, MSG_CLIPBOARD = 6 };

struct viewer {
    struct client *c;
    int need_key;
    char name[64];
    /* What this viewer holds down, released if it goes away (the desktop
     * has one keyboard and pointer for everybody). */
    uint8_t keys[96]; /* evdev codes 0..767 */
    uint8_t buttons;
    /* For the log: this stats window. */
    unsigned sent, skipped;
    size_t bytes, max_pending;
};

struct app {
    struct server *srv;
    struct pairing *pair;
    char ui_token[65];
    char state_dir[200];
    int enabled, port;
    char ws_name[64]; /* device name of the WebSocket being opened */
    int fps, kbps, width, height;
    char dshell_path[128]; /* the desktop compositor's control socket */

    struct viewer viewers[MAX_VIEWERS];
    int nviewers;

    /* Stream state, only while somebody watches. */
    struct dshell *ds;
    struct venc *enc;
    struct power_hold *awake; /* no suspend while streaming */
    char *cursor_css;         /* the desktop's pointer shape */
    int sigfd;
    uint64_t last_key_request;
    unsigned frames, dropped;
    unsigned stat_frames;
    uint64_t stat_since;
    uint8_t *msg;
    size_t msg_cap;
};

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000ull + ts.tv_nsec / 1000;
}

static const char *env_or(const char *name, const char *def)
{
    const char *v = getenv(name);
    return v && *v ? v : def;
}

/* --- TLS certificate ------------------------------------------------------ */

/* Self-signed P-256 certificate, made once; browsers ask to trust it on
 * the first visit. */
static int ensure_cert(const char *dir, char *cert, char *key, size_t n)
{
    snprintf(cert, n, "%s/cert.pem", dir);
    snprintf(key, n, "%s/key.pem", dir);
    if (access(cert, R_OK) == 0 && access(key, R_OK) == 0)
        return 0;

    mkdir(dir, 0700);
    char host[64] = "ubuntu-phablet";
    gethostname(host, sizeof(host) - 1);

    EVP_PKEY *pk = EVP_EC_gen("P-256");
    X509 *x = X509_new();
    if (!pk || !x)
        return -1;
    X509_set_version(x, 2);
    uint64_t serial;
    if (getentropy(&serial, sizeof(serial)) < 0)
        return -1;
    ASN1_INTEGER_set_uint64(X509_get_serialNumber(x), serial >> 1);
    X509_gmtime_adj(X509_getm_notBefore(x), -86400);
    X509_gmtime_adj(X509_getm_notAfter(x), 3650L * 86400);
    X509_set_pubkey(x, pk);
    X509_NAME *name = X509_get_subject_name(x);
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                               (unsigned char *)host, -1, -1, 0);
    X509_NAME_add_entry_by_txt(name, "O", MBSTRING_ASC,
                               (unsigned char *)"deskstream", -1, -1, 0);
    X509_set_issuer_name(x, name);
    char san[200];
    snprintf(san, sizeof(san), "DNS:%s.local,DNS:%s", host, host);
    X509V3_CTX v3;
    X509V3_set_ctx_nodb(&v3);
    X509V3_set_ctx(&v3, x, x, NULL, NULL, 0);
    X509_EXTENSION *ext = X509V3_EXT_conf_nid(NULL, &v3, NID_subject_alt_name, san);
    if (ext) {
        X509_add_ext(x, ext, -1);
        X509_EXTENSION_free(ext);
    }
    if (!X509_sign(x, pk, EVP_sha256()))
        return -1;

    mode_t old = umask(077);
    FILE *fk = fopen(key, "w"), *fc = fopen(cert, "w");
    umask(old);
    if (!fk || !fc)
        return -1;
    PEM_write_PrivateKey(fk, pk, NULL, NULL, 0, NULL, NULL);
    PEM_write_X509(fc, x);
    fclose(fk);
    fclose(fc);
    X509_free(x);
    EVP_PKEY_free(pk);
    syslog(LOG_NOTICE, "created TLS certificate %s", cert);
    return 0;
}

static void log_fingerprint(const char *cert)
{
    FILE *f = fopen(cert, "r");
    if (!f)
        return;
    X509 *x = PEM_read_X509(f, NULL, NULL, NULL);
    fclose(f);
    if (!x)
        return;
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned len;
    X509_digest(x, EVP_sha256(), md, &len);
    char hex[3 * EVP_MAX_MD_SIZE + 1] = "";
    for (unsigned i = 0; i < len; i++)
        sprintf(hex + 3 * i, "%02X%s", md[i], i + 1 < len ? ":" : "");
    syslog(LOG_NOTICE, "certificate SHA-256 %s", hex);
    X509_free(x);
}

/* --- streaming ------------------------------------------------------------ */

static void broadcast_frame(void *ctx, const uint8_t *data, size_t len, int key,
                            uint64_t ts)
{
    struct app *a = ctx;
    size_t need = len + 10;
    if (need > a->msg_cap) {
        uint8_t *m = realloc(a->msg, need);
        if (!m)
            return;
        a->msg = m;
        a->msg_cap = need;
    }
    /* [1][flags][timestamp us, LE u64][Annex-B access unit] */
    a->msg[0] = 1;
    a->msg[1] = key ? 1 : 0;
    for (int i = 0; i < 8; i++)
        a->msg[2 + i] = ts >> (8 * i);
    memcpy(a->msg + 10, data, len);

    int want_key = 0;
    for (int i = 0; i < a->nviewers; i++) {
        struct viewer *v = &a->viewers[i];
        size_t pending = server_client_pending(v->c);
        if (pending > v->max_pending)
            v->max_pending = pending;
        if (pending > MAX_PENDING)
            v->need_key = 1;
        if (v->need_key && (!key || pending > MAX_PENDING / 4)) {
            want_key = 1;
            v->skipped++;
            continue;
        }
        if (server_ws_send(v->c, 0, a->msg, need) == 0) {
            v->sent++;
            v->bytes += need;
            if (key)
                v->need_key = 0;
        }
    }
    uint64_t t = now_us();
    /* Every 10 s while frames flow: what each viewer got. Frames skipped
     * for a viewer whose connection falls behind show as a frozen picture
     * there until the next keyframe. */
    a->stat_frames++;
    if (!a->stat_since)
        a->stat_since = t;
    if (t - a->stat_since >= 10000000) {
        double secs = (t - a->stat_since) / 1e6;
        for (int i = 0; i < a->nviewers; i++) {
            struct viewer *v = &a->viewers[i];
            syslog(LOG_NOTICE, "stats %s: %.0f fps encoded, %.0f sent, %u skipped, "
                   "%.1f Mbit/s, queue max %zu KiB", server_client_addr(v->c),
                   a->stat_frames / secs, v->sent / secs, v->skipped,
                   v->bytes * 8 / secs / 1e6, v->max_pending >> 10);
            v->sent = v->skipped = 0;
            v->bytes = v->max_pending = 0;
        }
        a->stat_frames = 0;
        a->stat_since = t;
    }
    if (want_key && t - a->last_key_request > 500000) {
        venc_request_keyframe(a->enc);
        a->last_key_request = t;
    }
    a->frames++;
}

static void on_encoder(void *ctx, uint32_t events)
{
    struct app *a = ctx;
    if (a->enc)
        venc_drain(a->enc, broadcast_frame, a);
}

static void stream_stop(struct app *a);

/* A frame from the desktop: straight into a free encoder buffer. */
static void on_shell_frame(void *ctx, int slot)
{
    struct app *a = ctx;
    venc_drain(a->enc, broadcast_frame, a);
    struct venc_frame f;
    if (!venc_get_input(a->enc, &f)) {
        a->dropped++;
        dshell_release(a->ds, slot);
        return;
    }
    uint64_t ts = now_us();
    int stride;
    if (dshell_format(a->ds) == DS_FMT_NV12) {
        /* Converted on the desktop's GPU: rows into the encoder's layout. */
        const uint8_t *y, *uv;
        dshell_planes(a->ds, slot, &y, &uv, &stride);
        for (int r = 0; r < a->height; r++)
            memcpy(f.y + (size_t)r * f.stride, y + (size_t)r * stride, a->width);
        for (int r = 0; r < a->height / 2; r++)
            memcpy(f.uv + (size_t)r * f.stride, uv + (size_t)r * stride, a->width);
    } else {
        const uint8_t *px = dshell_frame(a->ds, slot, &stride);
        rgbx_to_nv12(px, stride, a->width, a->height, f.y, f.uv, f.stride);
    }
    dshell_release(a->ds, slot);
    venc_submit(a->enc, &f, ts);
}

static void notice(struct client *c, const char *text)
{
    char msg[256];
    int n = snprintf(msg, sizeof(msg), "{\"type\":\"notice\",\"text\":\"%s\"}", text);
    server_ws_send(c, 1, msg, n);
}

static void shell_lost(struct app *a)
{
    syslog(LOG_ERR, "the desktop went away");
    /* The browser reconnects by itself (to a fresh desktop); say why. */
    for (int i = 0; i < a->nviewers; i++) {
        struct client *c = a->viewers[i].c;
        /* Behind on video: the notice would wait behind it; just cut. */
        if (server_client_pending(c) > 64 * 1024) {
            server_client_abort(c);
            continue;
        }
        notice(c, "The desktop on the phone restarted. Apps that were open on it "
               "were closed.");
        server_client_close(c);
    }
    stream_stop(a);
}

/* The apps' sound (an Opus packet) to every viewer: binary message 3 +
 * packet. Viewers far behind on video skip it (it would only come late). */
static void on_shell_audio(void *ctx, const uint8_t *packet, size_t len)
{
    struct app *a = ctx;
    uint8_t m[1 + 1500];
    if (len > sizeof(m) - 1)
        return;
    m[0] = 3;
    memcpy(m + 1, packet, len);
    for (int i = 0; i < a->nviewers; i++)
        if (server_client_pending(a->viewers[i].c) <= MAX_PENDING)
            server_ws_send(a->viewers[i].c, 0, m, len + 1);
}

/* The desktop's pointer shape, for every viewer's own pointer (CSS). */
static void send_cursor(struct app *a, struct client *only)
{
    if (!a->cursor_css)
        return;
    size_t n = strlen(a->cursor_css) + 40;
    char *msg = malloc(n);
    if (!msg)
        return;
    int len = snprintf(msg, n, "{\"type\":\"cursor\",\"css\":\"%s\"}", a->cursor_css);
    for (int i = 0; i < a->nviewers; i++)
        if (!only || a->viewers[i].c == only)
            server_ws_send(a->viewers[i].c, 1, msg, len);
    free(msg);
}

static void on_shell(void *ctx, uint32_t events)
{
    struct app *a = ctx;
    if (!a->ds)
        return;
    if (dshell_read(a->ds, on_shell_frame, a) < 0 || dshell_broken(a->ds)) {
        shell_lost(a);
        return;
    }
    const char *css = dshell_take_cursor(a->ds);
    /* CSS from our own desktop: no quotes or backslashes expected; refuse
     * anything that would break the JSON. */
    if (css && !strpbrk(css, "\"\\\n")) {
        free(a->cursor_css);
        a->cursor_css = strdup(css);
        send_cursor(a, NULL);
    }
    /* An app copied text: onto every viewer's clipboard. Binary message
     * 2 + UTF-8 (no JSON escaping of arbitrary text). */
    size_t clen;
    const char *clip = dshell_take_clipboard(a->ds, &clen);
    uint8_t *m = clip ? malloc(clen + 1) : NULL;
    if (m) {
        m[0] = 2;
        memcpy(m + 1, clip, clen);
        for (int i = 0; i < a->nviewers; i++)
            server_ws_send(a->viewers[i].c, 0, m, clen + 1);
        free(m);
    }
}

/* Somebody else (another viewer) still holding this key or button? The
 * desktop has one keyboard and pointer: it only sees the combined state. */
static int others_hold_key(struct app *a, struct viewer *self, int code)
{
    for (int i = 0; i < a->nviewers; i++)
        if (&a->viewers[i] != self && (a->viewers[i].keys[code / 8] & (1 << (code % 8))))
            return 1;
    return 0;
}

static int others_hold_button(struct app *a, struct viewer *self, int b)
{
    for (int i = 0; i < a->nviewers; i++)
        if (&a->viewers[i] != self && (a->viewers[i].buttons & (1 << b)))
            return 1;
    return 0;
}

static void stream_stop(struct app *a)
{
    power_release(a->awake);
    a->awake = NULL;
    if (a->ds) {
        server_unwatch(a->srv, dshell_fd(a->ds));
        dshell_close(a->ds); /* the desktop stops drawing */
        a->ds = NULL;
    }
    if (a->enc) {
        server_unwatch(a->srv, venc_fd(a->enc));
        venc_close(a->enc);
        a->enc = NULL;
        syslog(LOG_NOTICE, "stream stopped (%u frames, %u dropped)", a->frames,
               a->dropped);
    }
}

static int stream_start(struct app *a)
{
    /* The little cores need ~20 ms per frame for the colour conversion
     * at the clocks schedutil picks for this load; the big ones 2-4 ms. */
    cpu_set_t big;
    CPU_ZERO(&big);
    for (int i = 4; i < 8; i++)
        CPU_SET(i, &big);
    sched_setaffinity(0, sizeof(big), &big);

    a->frames = a->dropped = 0;
    a->ds = dshell_open(a->dshell_path, a->width, a->height, a->fps, 3000);
    if (!a->ds)
        goto fail;
    dshell_size(a->ds, &a->width, &a->height);
    dshell_on_audio(a->ds, on_shell_audio, a);
    a->enc = venc_open(a->width, a->height, a->fps, a->kbps * 1000);
    if (!a->enc)
        goto fail;
    if (server_watch(a->srv, venc_fd(a->enc), EPOLLIN, on_encoder, a) < 0 ||
        server_watch(a->srv, dshell_fd(a->ds), EPOLLIN, on_shell, a) < 0)
        goto fail;
    dshell_redraw(a->ds);
    a->awake = power_hold("deskstream: PC desktop in use");
    syslog(LOG_NOTICE, "stream started: %dx%d@%d, %d kbit/s", a->width, a->height,
           a->fps, a->kbps);
    return 0;

fail:
    syslog(LOG_ERR, "could not start the stream");
    stream_stop(a);
    return -1;
}

/* --- server callbacks ------------------------------------------------------ */

/* --- HTTP API ---------------------------------------------------------------- */

static void reply_json(struct client *c, int code, const char *status,
                       const char *extra, const char *json)
{
    server_respond(c, code, status, "application/json", extra, json, strlen(json));
}

static void query_param(const char *query, const char *name, char *out, size_t n)
{
    size_t nl = strlen(name);
    out[0] = 0;
    for (const char *p = query; p && *p;) {
        if (!strncmp(p, name, nl) && p[nl] == '=') {
            p += nl + 1;
            size_t len = strcspn(p, "&");
            if (len >= n)
                len = n - 1;
            memcpy(out, p, len);
            out[len] = 0;
            /* ids are hex: anything else is rejected by the callee */
            return;
        }
        p = strchr(p, '&');
        if (p)
            p++;
    }
}

/* A short "Browser on OS" label from the User-Agent, unless the page sent
 * its own name. */
static void device_name(const struct http_request *r, char *out, size_t n)
{
    if (r->body_len) {
        size_t len = r->body_len < n - 1 ? r->body_len : n - 1;
        memcpy(out, r->body, len);
        out[len] = 0;
        return;
    }
    const char *ua = r->user_agent;
    const char *browser = strstr(ua, "Edg/") ? "Edge" :
                          strstr(ua, "Firefox/") ? "Firefox" :
                          strstr(ua, "Chrome/") ? "Chrome" :
                          strstr(ua, "Safari/") ? "Safari" : "Browser";
    const char *os = strstr(ua, "Android") ? "Android" :
                     strstr(ua, "iPad") ? "iPad" :
                     strstr(ua, "iPhone") ? "iPhone" :
                     strstr(ua, "Mac OS X") ? "Mac" :
                     strstr(ua, "Windows") ? "Windows" :
                     strstr(ua, "CrOS") ? "ChromeOS" :
                     strstr(ua, "Linux") ? "Linux" : "computer";
    snprintf(out, n, "%s on %s", browser, os);
}

static void set_enabled(struct app *a, int on)
{
    char path[256];
    snprintf(path, sizeof(path), "%s/disabled", a->state_dir);
    if (on) {
        unlink(path);
    } else {
        int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
        if (fd >= 0)
            close(fd);
        /* Everybody out; the stream stops with the last viewer. */
        for (int i = 0; i < a->nviewers; i++)
            server_client_close(a->viewers[i].c);
    }
    a->enabled = on;
    syslog(LOG_NOTICE, "remote desktop %s", on ? "enabled" : "disabled");
}

static size_t addresses_json(struct app *a, char *out, size_t n)
{
    struct ifaddrs *ifs;
    size_t o = snprintf(out, n, "\"addresses\":[");
    int first = 1;
    if (getifaddrs(&ifs) == 0) {
        for (struct ifaddrs *i = ifs; i && o < n; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET ||
                (i->ifa_flags & IFF_LOOPBACK) || !(i->ifa_flags & IFF_UP))
                continue;
            char ip[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr,
                      ip, sizeof(ip));
            /* NetworkManager's shared mode (the phone's hotspot) hands
             * out 10.42.x.x and the phone is the gateway there. */
            int shared = !strncmp(ip, "10.42.", 6);
            const char *kind =
                !strncmp(i->ifa_name, "usb", 3) || !strncmp(i->ifa_name, "rndis", 5) ? "usb" :
                !strncmp(i->ifa_name, "ap", 2) || !strncmp(i->ifa_name, "swlan", 5) ||
                (!strncmp(i->ifa_name, "wlan", 4) && shared) ? "hotspot" :
                !strncmp(i->ifa_name, "wlan", 4) ? "wifi" : "other";
            o += snprintf(out + o, n - o,
                          "%s{\"interface\":\"%s\",\"kind\":\"%s\",\"url\":\"https://%s:%d\"}",
                          first ? "" : ",", i->ifa_name, kind, ip, a->port);
            first = 0;
        }
        freeifaddrs(ifs);
    }
    if (o < n)
        o += snprintf(out + o, n - o, "]");
    return o;
}

static void local_status(struct app *a, struct client *c)
{
    static char json[16384];
    char host[64] = "";
    gethostname(host, sizeof(host) - 1);
    size_t o = snprintf(json, sizeof(json),
                        "{\"enabled\":%s,\"port\":%d,\"hostname\":\"%s\",",
                        a->enabled ? "true" : "false", a->port, host);
    o += addresses_json(a, json + o, sizeof(json) - o);
    o += snprintf(json + o, sizeof(json) - o, ",\"viewers\":[");
    for (int i = 0; i < a->nviewers && o < sizeof(json); i++) {
        char name[160];
        json_escape(name, sizeof(name), a->viewers[i].name);
        o += snprintf(json + o, sizeof(json) - o, "%s{\"name\":\"%s\",\"ip\":\"%s\"}",
                      i ? "," : "", name, server_client_addr(a->viewers[i].c));
    }
    o += snprintf(json + o, sizeof(json) - o, "],");
    o += pairing_json(a->pair, json + o, sizeof(json) - o);
    snprintf(json + o, sizeof(json) - o, "}");
    reply_json(c, 200, "OK", NULL, json);
}

static void handle_local(struct app *a, struct client *c, const struct http_request *r)
{
    /* Constant-time token check. */
    unsigned char diff = strlen(r->bearer) != 64;
    for (int i = 0; i < 64 && r->bearer[i]; i++)
        diff |= r->bearer[i] ^ a->ui_token[i];
    if (diff) {
        reply_json(c, 401, "Unauthorized", NULL, "{\"error\":\"token\"}");
        return;
    }
    char id[32];
    query_param(r->query, "id", id, sizeof(id));
    int post = !strcmp(r->method, "POST");
    if (!strcmp(r->path, "/local/status")) {
        local_status(a, c);
    } else if (post && !strcmp(r->path, "/local/enable")) {
        set_enabled(a, r->body_len && r->body[0] == '1');
        local_status(a, c);
    } else if (post && (!strcmp(r->path, "/local/approve") ||
                        !strcmp(r->path, "/local/deny"))) {
        pairing_decide(a->pair, id, !strcmp(r->path, "/local/approve"));
        local_status(a, c);
    } else if (!strcmp(r->path, "/local/usb")) {
        if (post) {
            char mode[32];
            size_t n = r->body_len < sizeof(mode) - 1 ? r->body_len : sizeof(mode) - 1;
            memcpy(mode, r->body, n);
            mode[n] = 0;
            if (usbmode_set(mode) < 0) {
                reply_json(c, 400, "Bad Request", NULL, "{\"error\":\"mode\"}");
                return;
            }
        }
        char cur[64] = "", saved[64] = "", json[200];
        if (usbmode_get(cur, sizeof(cur), saved, sizeof(saved)) < 0) {
            reply_json(c, 503, "Service Unavailable", NULL, "{\"error\":\"usb-moded\"}");
            return;
        }
        /* usb-moded mode names are plain identifiers. */
        snprintf(json, sizeof(json), "{\"mode\":\"%s\",\"saved\":\"%s\"}", cur, saved);
        reply_json(c, 200, "OK", NULL, json);
    } else if (post && !strcmp(r->path, "/local/forget")) {
        pairing_forget(a->pair, id);
        local_status(a, c);
    } else {
        reply_json(c, 404, "Not Found", NULL, "{\"error\":\"not found\"}");
    }
}

static void on_request(void *ctx, struct client *c, const struct http_request *r)
{
    struct app *a = ctx;
    if (r->local) {
        handle_local(a, c, r);
        return;
    }
    if (!a->enabled) {
        reply_json(c, 503, "Service Unavailable", NULL, "{\"error\":\"disabled\"}");
        return;
    }
    const char *ip = server_client_addr(c);
    if (!strcmp(r->path, "/api/session")) {
        if (pairing_device_valid(a->pair, r->cookie_token, ip, NULL, 0))
            reply_json(c, 200, "OK", NULL, "{\"trusted\":true}");
        else
            reply_json(c, 401, "Unauthorized", NULL, "{\"trusted\":false}");
    } else if (!strcmp(r->path, "/api/pair") && !strcmp(r->method, "POST")) {
        char name[64], id[17], code[5], json[128];
        int retry;
        device_name(r, name, sizeof(name));
        if (pairing_request(a->pair, name, ip, id, code, &retry) < 0) {
            char hdr[48];
            snprintf(hdr, sizeof(hdr), "Retry-After: %d\r\n", retry);
            snprintf(json, sizeof(json), "{\"retryAfter\":%d}", retry);
            reply_json(c, 429, "Too Many Requests", hdr, json);
            return;
        }
        snprintf(json, sizeof(json), "{\"id\":\"%s\",\"code\":\"%s\"}", id, code);
        reply_json(c, 202, "Accepted", NULL, json);
    } else if (!strcmp(r->path, "/api/pair")) {
        char id[32], token[65];
        query_param(r->query, "id", id, sizeof(id));
        switch (pairing_poll(a->pair, id, token)) {
        case PAIR_WAITING:
            reply_json(c, 202, "Accepted", NULL, "{\"state\":\"waiting\"}");
            break;
        case PAIR_ALLOWED: {
            char hdr[200];
            snprintf(hdr, sizeof(hdr),
                     "Set-Cookie: ds=%s; Path=/; Max-Age=31536000; Secure; "
                     "HttpOnly; SameSite=Strict\r\n", token);
            reply_json(c, 200, "OK", hdr, "{\"state\":\"allowed\"}");
            explicit_bzero(token, sizeof(token));
            break;
        }
        case PAIR_DENIED:
            reply_json(c, 403, "Forbidden", NULL, "{\"state\":\"denied\"}");
            break;
        default:
            reply_json(c, 404, "Not Found", NULL, "{\"state\":\"unknown\"}");
        }
    } else {
        reply_json(c, 404, "Not Found", NULL, "{\"error\":\"not found\"}");
    }
}

static int on_ws_allowed(void *ctx, const char *token)
{
    struct app *a = ctx;
    a->ws_name[0] = 0;
    return a->enabled && pairing_device_valid(a->pair, token, NULL, a->ws_name,
                                              sizeof(a->ws_name));
}

static void on_pairing_changed(void *ctx)
{
    (void)ctx;
}

static void on_pairing_fd(void *ctx, uint32_t events)
{
    struct app *a = ctx;
    pairing_dispatch(a->pair);
}

/* Random token for the phone UI, readable by the phone user only. */
static int write_ui_token(struct app *a, uid_t uid, gid_t gid)
{
    char raw[32];
    if (getrandom(raw, sizeof(raw), 0) != sizeof(raw))
        return -1;
    for (int i = 0; i < 32; i++)
        sprintf(a->ui_token + 2 * i, "%02x", (unsigned char)raw[i]);
    mkdir("/run/deskstream", 0755);
    const char *path = "/run/deskstream/ui-token";
    unlink(path);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;
    int ok = write(fd, a->ui_token, 64) == 64 && fchown(fd, uid, gid) == 0;
    close(fd);
    return ok ? 0 : -1;
}

static void on_ws_open(void *ctx, struct client *c)
{
    struct app *a = ctx;
    if (a->nviewers == MAX_VIEWERS) {
        server_client_close(c);
        return;
    }
    if (!a->nviewers && stream_start(a) < 0) {
        /* deskshell starts with the phone's session; the browser retries. */
        notice(c, "The desktop on the phone is not running yet (it starts with the "
               "phone's session). Trying again…");
        server_client_close(c);
        return;
    }
    a->viewers[a->nviewers] = (struct viewer){ .c = c, .need_key = 1 };
    snprintf(a->viewers[a->nviewers].name, sizeof(a->viewers[0].name), "%s",
             a->ws_name[0] ? a->ws_name : "Browser");
    a->nviewers++;
    char hello[128];
    int n = snprintf(hello, sizeof(hello),
                     "{\"type\":\"hello\",\"width\":%d,\"height\":%d,\"fps\":%d}",
                     a->width, a->height, a->fps);
    server_ws_send(c, 1, hello, n);
    send_cursor(a, c);
    venc_request_keyframe(a->enc);
    a->last_key_request = now_us();
    syslog(LOG_NOTICE, "viewer %s connected (%d)", server_client_addr(c),
           a->nviewers);
}

static void on_ws_close(void *ctx, struct client *c)
{
    struct app *a = ctx;
    for (int i = 0; i < a->nviewers; i++)
        if (a->viewers[i].c == c) {
            struct viewer *v = &a->viewers[i];
            for (int k = 0; a->ds && k < 768; k++)
                if ((v->keys[k / 8] & (1 << (k % 8))) && !others_hold_key(a, v, k))
                    dshell_key(a->ds, k, 0);
            for (int b = 0; a->ds && b < 3; b++)
                if ((v->buttons & (1 << b)) && !others_hold_button(a, v, b))
                    dshell_button(a->ds, b, 0);
            a->viewers[i] = a->viewers[--a->nviewers];
            break;
        }
    syslog(LOG_NOTICE, "viewer %s left (%d)", server_client_addr(c), a->nviewers);
    if (!a->nviewers)
        stream_stop(a);
}

static void on_ws_message(void *ctx, struct client *c, int text,
                          const uint8_t *d, size_t len)
{
    struct app *a = ctx;
    if (text || !len || !a->ds)
        return;
    struct viewer *v = NULL;
    for (int i = 0; i < a->nviewers; i++)
        if (a->viewers[i].c == c)
            v = &a->viewers[i];
    switch (d[0]) {
    case MSG_MOVE:
        if (len >= 5)
            dshell_move(a->ds, d[1] | d[2] << 8, d[3] | d[4] << 8);
        break;
    case MSG_BUTTON:
        if (len >= 3 && d[1] < 3) {
            int others = v && others_hold_button(a, v, d[1]);
            if (v)
                v->buttons = d[2] ? v->buttons | (1 << d[1]) : v->buttons & ~(1 << d[1]);
            if (!others)
                dshell_button(a->ds, d[1], d[2]);
        }
        break;
    case MSG_WHEEL:
        if (len >= 3)
            dshell_wheel(a->ds, (int8_t)d[1], (int8_t)d[2]);
        break;
    case MSG_KEY:
        if (len >= 4) {
            int code = d[1] | d[2] << 8;
            if (code >= 768)
                break;
            int others = v && others_hold_key(a, v, code);
            if (v) {
                if (d[3])
                    v->keys[code / 8] |= 1 << (code % 8);
                else
                    v->keys[code / 8] &= ~(1 << (code % 8));
            }
            if (!others)
                dshell_key(a->ds, code, d[3]);
        }
        break;
    case MSG_CLIPBOARD:
        dshell_clipboard(a->ds, d + 1, len - 1);
        break;
    case MSG_KEYFRAME:
        for (int i = 0; i < a->nviewers; i++)
            if (a->viewers[i].c == c)
                a->viewers[i].need_key = 1;
        if (now_us() - a->last_key_request > 500000) {
            venc_request_keyframe(a->enc);
            dshell_redraw(a->ds);
            a->last_key_request = now_us();
        }
        break;
    }
    if (a->ds && dshell_broken(a->ds))
        shell_lost(a);
}

static void on_signal(void *ctx, uint32_t events)
{
    struct app *a = ctx;
    struct signalfd_siginfo si;
    while (read(a->sigfd, &si, sizeof(si)) == sizeof(si))
        syslog(LOG_NOTICE, "signal %u", si.ssi_signo);
    server_quit(a->srv);
}

int main(void)
{
    openlog("deskstream", LOG_PID | LOG_PERROR, LOG_DAEMON);
    signal(SIGPIPE, SIG_IGN);

    struct app a = { 0 };
    a.fps = atoi(env_or("DESKSTREAM_FPS", "60"));
    a.kbps = atoi(env_or("DESKSTREAM_KBPS", "12000"));
    if (sscanf(env_or("DESKSTREAM_SIZE", "1920x1080"), "%dx%d", &a.width,
               &a.height) != 2 || a.width % 16 || a.height % 2) {
        syslog(LOG_ERR, "DESKSTREAM_SIZE: width must be a multiple of 16");
        return 1;
    }
    if (a.fps < 1 || a.fps > 60)
        a.fps = 30;

    snprintf(a.state_dir, sizeof(a.state_dir), "%s",
             env_or("DESKSTREAM_STATE", "/userdata/system-data/var/lib/deskstream"));
    char cert[256], key[256];
    if (ensure_cert(a.state_dir, cert, key, sizeof(cert)) < 0) {
        syslog(LOG_ERR, "no TLS certificate");
        return 1;
    }
    log_fingerprint(cert);

    static const struct server_handlers handlers = {
        .request = on_request,
        .ws_allowed = on_ws_allowed,
        .ws_open = on_ws_open,
        .ws_message = on_ws_message,
        .ws_close = on_ws_close,
    };
    int port = atoi(env_or("DESKSTREAM_PORT", "8443"));
    a.port = port;
    a.srv = server_new(port, cert, key,
                       env_or("DESKSTREAM_WWW", "/usr/share/deskstream/www"),
                       &handlers, &a);
    if (!a.srv)
        return 1;
    const char *user = env_or("DESKSTREAM_USER", "phablet");
    struct passwd *pw = getpwnam(user);
    if (!pw) {
        syslog(LOG_ERR, "no user %s", user);
        return 1;
    }
    snprintf(a.dshell_path, sizeof(a.dshell_path), "%s",
             env_or("DESKSTREAM_DESKTOP", ""));
    if (!a.dshell_path[0])
        snprintf(a.dshell_path, sizeof(a.dshell_path), "/run/user/%u/deskshell-control",
                 (unsigned)pw->pw_uid);
    a.pair = pairing_new(a.state_dir, pw->pw_uid, pw->pw_gid, on_pairing_changed, &a);
    server_watch(a.srv, pairing_fd(a.pair), EPOLLIN, on_pairing_fd, &a);
    if (write_ui_token(&a, pw->pw_uid, pw->pw_gid) < 0)
        syslog(LOG_ERR, "could not write /run/deskstream/ui-token: %m");
    if (server_listen_local(a.srv, atoi(env_or("DESKSTREAM_LOCAL_PORT", "8444"))) < 0)
        syslog(LOG_ERR, "no local API");
    char disabled[256];
    snprintf(disabled, sizeof(disabled), "%s/disabled", a.state_dir);
    a.enabled = access(disabled, F_OK) != 0;

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    a.sigfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    server_watch(a.srv, a.sigfd, EPOLLIN, on_signal, &a);

    syslog(LOG_NOTICE, "listening on port %d", port);
    server_run(a.srv);

    stream_stop(&a);
    syslog(LOG_NOTICE, "exiting");
    return 0;
}
