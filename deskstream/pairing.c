/*
 * Trusting browsers without a password.
 *
 * A browser asks (POST /api/pair); the phone shows a notification with
 * Allow / Deny and a 4-digit code that the browser shows as well, so the
 * user can tell requests apart. Only one request is open at a time; it
 * expires after REQUEST_TTL, and a refusal blocks new ones for a while.
 * An allowed browser gets a random device token as a long-lived cookie;
 * only its SHA-256 is stored (STATE/devices), with a name and last use.
 *
 * The notification is sent from a child process that drops to the phone
 * user and talks to the session bus (org.freedesktop.Notifications, a
 * Lomiri snap decision); the answer comes back through a pipe.
 */
#define _GNU_SOURCE
#include "pairing.h"

#include <dbus/dbus.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#include <openssl/sha.h>

#define MAX_DEVICES 32
#define REQUEST_TTL 120
#define DENY_COOLDOWN 20

struct device {
    char id[17];
    unsigned char hash[SHA256_DIGEST_LENGTH];
    char name[64];
    char ip[48];
    time_t created, last_seen;
};

struct request {
    int active;
    enum pairing_state state;
    char id[17];
    char code[5];
    char name[64];
    char ip[48];
    time_t started;
    char token[65];
    pid_t child;
};

struct pairing {
    char path[256];
    uid_t uid;
    gid_t gid;
    pairing_changed_cb cb;
    void *ctx;
    int pipe[2];
    struct device dev[MAX_DEVICES];
    int ndev;
    struct request req;
    time_t cooldown_until;
    time_t last_save;
};

static time_t now_wall(void)
{
    return time(NULL);
}

static void random_hex(char *out, int bytes)
{
    unsigned char raw[32];
    if (getrandom(raw, bytes, 0) != bytes)
        abort();
    for (int i = 0; i < bytes; i++)
        sprintf(out + 2 * i, "%02x", raw[i]);
}

size_t json_escape(char *out, size_t n, const char *s)
{
    size_t o = 0;
    for (; *s && o + 7 < n; s++) {
        unsigned char ch = *s;
        if (ch == '"' || ch == '\\') {
            out[o++] = '\\';
            out[o++] = ch;
        } else if (ch < 0x20) {
            o += snprintf(out + o, n - o, "\\u%04x", ch);
        } else {
            out[o++] = ch;
        }
    }
    out[o] = 0;
    return o;
}

/* Printable, no separators: names come from browsers. */
static void clean_name(char *dst, size_t n, const char *src)
{
    size_t o = 0;
    for (; *src && o + 1 < n; src++) {
        unsigned char ch = *src;
        if (ch >= 0x20 && ch != 0x7f && ch != '\t')
            dst[o++] = ch;
    }
    dst[o] = 0;
    if (!o)
        snprintf(dst, n, "Browser");
}

/* --- storage --------------------------------------------------------------- */

static void save(struct pairing *p)
{
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s.new", p->path);
    mode_t old = umask(077);
    FILE *f = fopen(tmp, "w");
    umask(old);
    if (!f) {
        syslog(LOG_ERR, "pairing: %s: %m", tmp);
        return;
    }
    for (int i = 0; i < p->ndev; i++) {
        struct device *d = &p->dev[i];
        char hash[65];
        for (int k = 0; k < 32; k++)
            sprintf(hash + 2 * k, "%02x", d->hash[k]);
        fprintf(f, "%s\t%s\t%lld\t%lld\t%s\t%s\n", d->id, hash,
                (long long)d->created, (long long)d->last_seen, d->ip, d->name);
    }
    fclose(f);
    rename(tmp, p->path);
    p->last_save = now_wall();
}

static void load(struct pairing *p)
{
    FILE *f = fopen(p->path, "r");
    if (!f)
        return;
    char line[512];
    while (p->ndev < MAX_DEVICES && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\n")] = 0;
        char *field[6];
        int nf = 0;
        for (char *t = line; nf < 6; nf++) {
            field[nf] = t;
            if (nf == 5)
                break;
            t = strchr(t, '\t');
            if (!t)
                break;
            *t++ = 0;
        }
        if (nf != 5 || strlen(field[0]) != 16 || strlen(field[1]) != 64)
            continue;
        struct device *d = &p->dev[p->ndev++];
        snprintf(d->id, sizeof(d->id), "%s", field[0]);
        for (int k = 0; k < 32; k++)
            sscanf(field[1] + 2 * k, "%2hhx", &d->hash[k]);
        d->created = atoll(field[2]);
        d->last_seen = atoll(field[3]);
        snprintf(d->ip, sizeof(d->ip), "%s", field[4]);
        clean_name(d->name, sizeof(d->name), field[5]);
    }
    fclose(f);
}

/* --- the phone's notification ---------------------------------------------- */

static void append_hint(DBusMessageIter *dict, const char *key, const char *value)
{
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &value);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

/* Child: show the snap decision, wait for the answer, report 'a'/'d'/'t'. */
static void notify_child(struct pairing *p, int out)
{
    char addr[64];
    snprintf(addr, sizeof(addr), "unix:path=/run/user/%u/bus", (unsigned)p->uid);
    if (setgroups(0, NULL) < 0 || setresgid(p->gid, p->gid, p->gid) < 0 ||
        setresuid(p->uid, p->uid, p->uid) < 0)
        _exit(1);

    DBusError err;
    dbus_error_init(&err);
    DBusConnection *bus = dbus_connection_open_private(addr, &err);
    if (!bus || !dbus_bus_register(bus, &err))
        _exit(2);
    dbus_bus_add_match(bus, "type='signal',interface='org.freedesktop.Notifications'",
                       &err);

    DBusMessage *m = dbus_message_new_method_call(
        "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
        "org.freedesktop.Notifications", "Notify");
    const char *app = "deskstream", *icon = "computer-symbolic";
    const char *summary = "Connect to the phone desktop?";
    char body[300];
    snprintf(body, sizeof(body), "%s (%s) asks for access.\nCode on its screen: %s",
             p->req.name, p->req.ip, p->req.code);
    const char *bodyp = body;
    dbus_uint32_t replaces = 0;
    dbus_int32_t timeout = REQUEST_TTL * 1000;
    DBusMessageIter it, arr, dict;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &app);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &replaces);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &icon);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &summary);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &bodyp);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "s", &arr);
    const char *actions[] = { "allow", "Allow", "deny", "Deny" };
    for (int i = 0; i < 4; i++)
        dbus_message_iter_append_basic(&arr, DBUS_TYPE_STRING, &actions[i]);
    dbus_message_iter_close_container(&it, &arr);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    append_hint(&dict, "x-lomiri-snap-decisions", "true");
    append_hint(&dict, "x-lomiri-private-affirmative-tint", "true");
    dbus_message_iter_close_container(&it, &dict);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &timeout);

    DBusMessage *reply = dbus_connection_send_with_reply_and_block(bus, m, 5000, &err);
    dbus_message_unref(m);
    dbus_uint32_t nid = 0;
    if (!reply || !dbus_message_get_args(reply, &err, DBUS_TYPE_UINT32, &nid,
                                         DBUS_TYPE_INVALID))
        _exit(3);
    dbus_message_unref(reply);

    char result = 't';
    time_t end = time(NULL) + REQUEST_TTL;
    while (time(NULL) < end && dbus_connection_read_write(bus, 1000)) {
        DBusMessage *sig;
        while ((sig = dbus_connection_pop_message(bus))) {
            dbus_uint32_t id = 0;
            const char *key = NULL;
            if (dbus_message_is_signal(sig, "org.freedesktop.Notifications",
                                       "ActionInvoked") &&
                dbus_message_get_args(sig, NULL, DBUS_TYPE_UINT32, &id,
                                      DBUS_TYPE_STRING, &key, DBUS_TYPE_INVALID) &&
                id == nid) {
                result = !strcmp(key, "allow") ? 'a' : 'd';
            } else if (dbus_message_is_signal(sig, "org.freedesktop.Notifications",
                                              "NotificationClosed") &&
                       dbus_message_get_args(sig, NULL, DBUS_TYPE_UINT32, &id,
                                             DBUS_TYPE_INVALID) &&
                       id == nid && result == 't') {
                result = 'd'; /* dismissed */
            }
            dbus_message_unref(sig);
            if (result != 't')
                goto done;
        }
    }
done:
    if (result == 't') {
        /* Take the bubble away when nobody answered. */
        DBusMessage *c = dbus_message_new_method_call(
            "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
            "org.freedesktop.Notifications", "CloseNotification");
        dbus_message_append_args(c, DBUS_TYPE_UINT32, &nid, DBUS_TYPE_INVALID);
        dbus_connection_send(bus, c, NULL);
        dbus_connection_flush(bus);
        dbus_message_unref(c);
    }
    char msg[18];
    memcpy(msg, p->req.id, 16);
    msg[16] = result;
    if (write(out, msg, 17) != 17)
        _exit(4);
    _exit(0);
}

static void ask_phone(struct pairing *p)
{
    pid_t pid = fork();
    if (pid == 0) {
        close(p->pipe[0]);
        notify_child(p, p->pipe[1]);
    }
    if (pid < 0)
        syslog(LOG_ERR, "pairing: fork: %m");
    p->req.child = pid;
}

static void end_request(struct pairing *p)
{
    if (p->req.child > 0) {
        kill(p->req.child, SIGTERM);
        waitpid(p->req.child, NULL, 0);
    }
    explicit_bzero(&p->req, sizeof(p->req));
}

/* --- API ------------------------------------------------------------------------ */

struct pairing *pairing_new(const char *state_dir, uid_t uid, gid_t gid,
                            pairing_changed_cb cb, void *ctx)
{
    struct pairing *p = calloc(1, sizeof(*p));
    snprintf(p->path, sizeof(p->path), "%s/devices", state_dir);
    p->uid = uid;
    p->gid = gid;
    p->cb = cb;
    p->ctx = ctx;
    if (pipe2(p->pipe, O_CLOEXEC | O_NONBLOCK) < 0) {
        free(p);
        return NULL;
    }
    load(p);
    return p;
}

int pairing_fd(struct pairing *p)
{
    return p->pipe[0];
}

static void expire(struct pairing *p)
{
    if (p->req.active && p->req.state == PAIR_WAITING &&
        now_wall() - p->req.started > REQUEST_TTL) {
        p->req.state = PAIR_DENIED;
        if (p->req.child > 0) {
            kill(p->req.child, SIGTERM);
            waitpid(p->req.child, NULL, 0);
            p->req.child = 0;
        }
    }
    /* Answered requests linger a little so the browser's poll sees them. */
    if (p->req.active && p->req.state != PAIR_WAITING &&
        now_wall() - p->req.started > REQUEST_TTL + 30)
        end_request(p);
}

void pairing_dispatch(struct pairing *p)
{
    char msg[17];
    while (read(p->pipe[0], msg, 17) == 17) {
        char id[17];
        memcpy(id, msg, 16);
        id[16] = 0;
        if (msg[16] != 't')
            pairing_decide(p, id, msg[16] == 'a');
    }
    if (p->req.child > 0 && waitpid(p->req.child, NULL, WNOHANG) == p->req.child)
        p->req.child = 0;
}

int pairing_request(struct pairing *p, const char *name, const char *ip,
                    char id[17], char code[5], int *retry_after)
{
    expire(p);
    time_t t = now_wall();
    *retry_after = 0;
    if (t < p->cooldown_until) {
        *retry_after = p->cooldown_until - t;
        return -1;
    }
    if (p->req.active && p->req.state == PAIR_WAITING) {
        if (strcmp(p->req.ip, ip)) {
            *retry_after = REQUEST_TTL - (t - p->req.started);
            return -1;
        }
        end_request(p); /* same browser asks again: start over */
    } else if (p->req.active) {
        end_request(p);
    }
    p->req.active = 1;
    p->req.state = PAIR_WAITING;
    p->req.started = t;
    random_hex(p->req.id, 8);
    unsigned v;
    if (getrandom(&v, sizeof(v), 0) != sizeof(v))
        abort();
    snprintf(p->req.code, sizeof(p->req.code), "%04u", v % 10000);
    clean_name(p->req.name, sizeof(p->req.name), name);
    snprintf(p->req.ip, sizeof(p->req.ip), "%s", ip);
    memcpy(id, p->req.id, 17);
    memcpy(code, p->req.code, 5);
    syslog(LOG_NOTICE, "pairing request from %s (%s), code %s", p->req.name, ip,
           p->req.code);
    ask_phone(p);
    p->cb(p->ctx);
    return 0;
}

enum pairing_state pairing_poll(struct pairing *p, const char *id, char token[65])
{
    expire(p);
    if (!p->req.active || strcmp(p->req.id, id))
        return PAIR_UNKNOWN;
    enum pairing_state st = p->req.state;
    if (st == PAIR_ALLOWED) {
        memcpy(token, p->req.token, 65);
        end_request(p); /* hand the token out once */
    } else if (st == PAIR_DENIED) {
        end_request(p);
    }
    return st;
}

int pairing_decide(struct pairing *p, const char *id, int allow)
{
    expire(p);
    if (!p->req.active || p->req.state != PAIR_WAITING || strcmp(p->req.id, id))
        return -1;
    if (!allow) {
        p->req.state = PAIR_DENIED;
        p->cooldown_until = now_wall() + DENY_COOLDOWN;
        syslog(LOG_NOTICE, "pairing with %s denied", p->req.name);
    } else {
        if (p->ndev == MAX_DEVICES) { /* forget the longest unused */
            int old = 0;
            for (int i = 1; i < p->ndev; i++)
                if (p->dev[i].last_seen < p->dev[old].last_seen)
                    old = i;
            p->dev[old] = p->dev[--p->ndev];
        }
        struct device *d = &p->dev[p->ndev++];
        memset(d, 0, sizeof(*d));
        random_hex(d->id, 8);
        random_hex(p->req.token, 32);
        SHA256((unsigned char *)p->req.token, 64, d->hash);
        snprintf(d->name, sizeof(d->name), "%s", p->req.name);
        snprintf(d->ip, sizeof(d->ip), "%s", p->req.ip);
        d->created = d->last_seen = now_wall();
        p->req.state = PAIR_ALLOWED;
        save(p);
        syslog(LOG_NOTICE, "paired with %s (%s)", d->name, d->ip);
    }
    if (p->req.child > 0) {
        kill(p->req.child, SIGTERM); /* answered elsewhere: drop the bubble */
        waitpid(p->req.child, NULL, 0);
        p->req.child = 0;
    }
    p->cb(p->ctx);
    return 0;
}

int pairing_device_valid(struct pairing *p, const char *token, const char *ip,
                         char *name, size_t name_len)
{
    if (strlen(token) != 64)
        return 0;
    unsigned char h[SHA256_DIGEST_LENGTH];
    SHA256((const unsigned char *)token, 64, h);
    for (int i = 0; i < p->ndev; i++) {
        unsigned char diff = 0;
        for (int k = 0; k < SHA256_DIGEST_LENGTH; k++)
            diff |= p->dev[i].hash[k] ^ h[k];
        if (diff)
            continue;
        p->dev[i].last_seen = now_wall();
        if (ip)
            snprintf(p->dev[i].ip, sizeof(p->dev[i].ip), "%s", ip);
        if (name)
            snprintf(name, name_len, "%s", p->dev[i].name);
        if (now_wall() - p->last_save > 600)
            save(p);
        return 1;
    }
    return 0;
}

int pairing_forget(struct pairing *p, const char *device_id)
{
    for (int i = 0; i < p->ndev; i++)
        if (!strcmp(p->dev[i].id, device_id)) {
            syslog(LOG_NOTICE, "forgot %s", p->dev[i].name);
            p->dev[i] = p->dev[--p->ndev];
            save(p);
            p->cb(p->ctx);
            return 0;
        }
    return -1;
}

size_t pairing_json(struct pairing *p, char *out, size_t n)
{
    expire(p);
    size_t o = snprintf(out, n, "\"devices\":[");
    char name[160];
    for (int i = 0; i < p->ndev && o < n; i++) {
        json_escape(name, sizeof(name), p->dev[i].name);
        o += snprintf(out + o, n - o,
                      "%s{\"id\":\"%s\",\"name\":\"%s\",\"ip\":\"%s\",\"lastSeen\":%lld}",
                      i ? "," : "", p->dev[i].id, name, p->dev[i].ip,
                      (long long)p->dev[i].last_seen);
    }
    if (o < n)
        o += snprintf(out + o, n - o, "],\"pending\":");
    if (o < n && p->req.active && p->req.state == PAIR_WAITING) {
        json_escape(name, sizeof(name), p->req.name);
        o += snprintf(out + o, n - o,
                      "{\"id\":\"%s\",\"name\":\"%s\",\"ip\":\"%s\",\"code\":\"%s\"}",
                      p->req.id, name, p->req.ip, p->req.code);
    } else if (o < n) {
        o += snprintf(out + o, n - o, "null");
    }
    return o < n ? o : n - 1;
}
