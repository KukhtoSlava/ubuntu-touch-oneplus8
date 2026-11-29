/*
 * deskctl: drive the phone desktop (deskshell) for automated tests.
 *
 * Speaks the same protocol as deskstream (dshell.c), takes commands on
 * stdin, one per line, and answers "ok ..." or "err ...":
 *
 *   open W H          start the desktop's frames at W x H
 *   close             stop them
 *   move X Y          pointer to desktop coordinates
 *   click [B]         press+release button B (0 left, 1 middle, 2 right)
 *   down B / up B     press / release
 *   wheel DX DY       wheel notches
 *   key CODE          press+release an evdev key
 *   keydown/keyup CODE
 *   shot PATH         latest frame as raw RGBX (W x H, top-down) into PATH
 *   frames            how many frames came so far
 *   cursor            the pointer shape the desktop asked for last (CSS)
 *   launch APPID      start or raise an app, as a dock click does
 *   clip TEXT         put TEXT on the apps' clipboard (as a viewer's paste)
 *   copied            the text an app copied last ("-" if none since open)
 *   audio             sound packets (Opus) so far and their bytes
 *   latency X Y       click there; time to the first new frame and until the
 *                     picture settles
 *   wait MS           sleep (frames keep coming meanwhile)
 *   quit
 *
 * DESKCTL_SOCKET overrides $XDG_RUNTIME_DIR/deskshell-control.
 */
#define _GNU_SOURCE
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "dshell.h"
#include "../deskshell/protocol.h"

static struct dshell *ds;
static int latest = -1;
static char last_cursor[96] = "-";
static unsigned nframes;
static char last_copied[4000] = "-";
static unsigned audio_packets, audio_bytes;

static void on_audio(void *ctx, const uint8_t *p, size_t len)
{
    (void)ctx;
    (void)p;
    audio_packets++;
    audio_bytes += len;
}

static void note_cursor(void)
{
    const char *c = ds ? dshell_take_cursor(ds) : NULL;
    if (c)
        snprintf(last_cursor, sizeof(last_cursor), "%s", c); /* (images cut short) */
    size_t len;
    const char *t = ds ? dshell_take_clipboard(ds, &len) : NULL;
    if (t) {
        if (len >= sizeof(last_copied))
            len = sizeof(last_copied) - 1;
        memcpy(last_copied, t, len);
        last_copied[len] = 0;
        for (char *q = last_copied; *q; q++) /* one line out */
            if (*q == '\n' || *q == '\r')
                *q = ' ';
    }
}

static void on_frame(void *ctx, int slot)
{
    (void)ctx;
    if (latest >= 0)
        dshell_release(ds, latest);
    latest = slot;
    nframes++;
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000ll + ts.tv_nsec / 1000000;
}

/* Take frames for ms milliseconds. */
static int pump(int ms)
{
    int64_t end = now_ms() + ms;
    do {
        int left = (int)(end - now_ms());
        struct pollfd p = { .fd = dshell_fd(ds), .events = POLLIN };
        if (poll(&p, 1, left > 0 ? left : 0) > 0 && dshell_read(ds, on_frame, NULL) < 0)
            return -1;
        note_cursor();
    } while (now_ms() < end);
    return 0;
}

int main(void)
{
    char path[256];
    const char *env = getenv("DESKCTL_SOCKET");
    snprintf(path, sizeof(path), "%s/deskshell-control",
             getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "/tmp");
    if (env)
        snprintf(path, sizeof(path), "%s", env);
    int w = 0, h = 0;
    char line[512];
    setvbuf(stdout, NULL, _IOLBF, 0);
    while (fgets(line, sizeof(line), stdin)) {
        char cmd[32] = "", arg[400] = "";
        int a = 0, b = 0;
        line[strcspn(line, "\n")] = 0;
        if (sscanf(line, "%31s %399[^\n]", cmd, arg) < 1)
            continue;
        int n = sscanf(arg, "%d %d", &a, &b);
        if (ds && pump(0) < 0) {
            printf("err desktop went away\n");
            dshell_close(ds);
            ds = NULL;
            latest = -1;
        }

        if (!strcmp(cmd, "open")) {
            if (ds) {
                printf("err already open\n");
                continue;
            }
            ds = dshell_open(path, n >= 1 ? a : 1920, n >= 2 ? b : 1080, 60, 5000);
            if (!ds) {
                printf("err open failed\n");
                continue;
            }
            dshell_size(ds, &w, &h);
            dshell_on_audio(ds, on_audio, NULL);
            dshell_redraw(ds);
            pump(300);
            printf("ok open %dx%d\n", w, h);
        } else if (!strcmp(cmd, "close")) {
            dshell_close(ds);
            ds = NULL;
            latest = -1;
            printf("ok close\n");
        } else if (!ds && strcmp(cmd, "wait") && strcmp(cmd, "quit")) {
            printf("err not open\n");
        } else if (!strcmp(cmd, "move") && n == 2) {
            dshell_move(ds, a, b);
            printf("ok move %d %d\n", a, b);
        } else if (!strcmp(cmd, "click")) {
            int btn = n >= 1 ? a : 0;
            dshell_button(ds, btn, 1);
            pump(60);
            dshell_button(ds, btn, 0);
            printf("ok click %d\n", btn);
        } else if (!strcmp(cmd, "down") && n >= 1) {
            dshell_button(ds, a, 1);
            printf("ok down %d\n", a);
        } else if (!strcmp(cmd, "up") && n >= 1) {
            dshell_button(ds, a, 0);
            printf("ok up %d\n", a);
        } else if (!strcmp(cmd, "wheel") && n == 2) {
            dshell_wheel(ds, a, b);
            printf("ok wheel\n");
        } else if (!strcmp(cmd, "key") && n >= 1) {
            dshell_key(ds, a, 1);
            pump(30);
            dshell_key(ds, a, 0);
            printf("ok key %d\n", a);
        } else if (!strcmp(cmd, "keydown") && n >= 1) {
            dshell_key(ds, a, 1);
            printf("ok keydown %d\n", a);
        } else if (!strcmp(cmd, "keyup") && n >= 1) {
            dshell_key(ds, a, 0);
            printf("ok keyup %d\n", a);
        } else if (!strcmp(cmd, "shot") && arg[0]) {
            /* A fresh frame of what is there now. */
            dshell_redraw(ds);
            unsigned before = nframes;
            for (int i = 0; i < 40 && nframes == before; i++)
                pump(50);
            FILE *f = latest >= 0 ? fopen(arg, "wb") : NULL;
            if (!f) {
                printf("err shot\n");
                continue;
            }
            int stride;
            if (dshell_format(ds) == DS_FMT_NV12) {
                /* Back to RGB (BT.709 limited) for the test bench. */
                const uint8_t *yp, *uvp;
                dshell_planes(ds, latest, &yp, &uvp, &stride);
                uint8_t *row = malloc((size_t)w * 4);
                for (int y = 0; y < h; y++) {
                    for (int x = 0; x < w; x++) {
                        float Y = (yp[(size_t)y * stride + x] - 16) * 1.164f;
                        const uint8_t *c = uvp + (size_t)(y / 2) * stride + (x & ~1);
                        float U = c[0] - 128.0f, V = c[1] - 128.0f;
                        float rgb[3] = { Y + 1.793f * V, Y - 0.213f * U - 0.533f * V,
                                         Y + 2.112f * U };
                        for (int k = 0; k < 3; k++)
                            row[x * 4 + k] = rgb[k] < 0 ? 0 : rgb[k] > 255 ? 255 : (uint8_t)rgb[k];
                        row[x * 4 + 3] = 255;
                    }
                    fwrite(row, 4, w, f);
                }
                free(row);
            } else {
                const uint8_t *px = dshell_frame(ds, latest, &stride);
                for (int y = 0; y < h; y++)
                    fwrite(px + (ptrdiff_t)y * stride, 4, w, f);
            }
            fclose(f);
            printf("ok shot %s %dx%d\n", arg, w, h);
        } else if (!strcmp(cmd, "latency") && n == 2) {
            /* Click at X Y; ms until the first new frame and until frames
             * stop coming for 300 ms (the app finished reacting). */
            pump(0);
            unsigned before = nframes;
            int64_t t0 = now_ms(), first = -1, last = t0;
            dshell_move(ds, a, b);
            dshell_button(ds, 0, 1);
            dshell_button(ds, 0, 0);
            while (now_ms() - last < 300 && now_ms() - t0 < 10000) {
                unsigned seen = nframes;
                pump(10);
                if (nframes != seen) {
                    last = now_ms();
                    if (first < 0)
                        first = last - t0;
                }
            }
            printf("ok latency first %lld ms, settled %lld ms, %u frames\n", (long long)first,
                   (long long)(last - t0), nframes - before);
        } else if (!strcmp(cmd, "launch") && arg[0]) {
            dshell_launch(ds, arg);
            printf("ok launch %s\n", arg);
        } else if (!strcmp(cmd, "cursor")) {
            pump(50);
            printf("ok cursor %s\n", last_cursor);
        } else if (!strcmp(cmd, "clip") && arg[0]) {
            dshell_clipboard(ds, arg, strlen(arg));
            printf("ok clip\n");
        } else if (!strcmp(cmd, "audio")) {
            pump(50);
            printf("ok audio %u %u\n", audio_packets, audio_bytes);
        } else if (!strcmp(cmd, "copied")) {
            pump(50);
            printf("ok copied %s\n", last_copied);
        } else if (!strcmp(cmd, "frames")) {
            printf("ok frames %u\n", nframes);
        } else if (!strcmp(cmd, "wait")) {
            if (ds)
                pump(a);
            else
                usleep((useconds_t)a * 1000);
            printf("ok wait\n");
        } else if (!strcmp(cmd, "quit")) {
            break;
        } else {
            printf("err unknown: %s\n", line);
        }
    }
    dshell_close(ds);
    return 0;
}
