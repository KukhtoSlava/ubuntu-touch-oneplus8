/*
 * encode-test: virtual desktop -> NV12 -> Venus H.264 -> file, with timing.
 *
 * Usage (root): encode-test [out.h264] [seconds] [fps] [kbit/s]
 */
#define _GNU_SOURCE
#include <poll.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "convert.h"
#include "mircap.h"
#include "venc.h"

#define W 1920
#define H 1080
/* Right of the 1080 px wide phone panel. */
#define VX 1080
#define VY 0

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000ull + ts.tv_nsec / 1000;
}

struct stats {
    FILE *out;
    size_t bytes;
    int frames, keyframes;
    uint64_t lat_sum, lat_max;
};

static void on_output(void *ctx, const uint8_t *data, size_t len, int key,
                      uint64_t ts)
{
    struct stats *s = ctx;
    uint64_t lat = now_us() - ts;
    fwrite(data, 1, len, s->out);
    s->bytes += len;
    s->frames++;
    s->keyframes += key;
    s->lat_sum += lat;
    if (lat > s->lat_max)
        s->lat_max = lat;
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/tmp/desk.h264";
    int seconds = argc > 2 ? atoi(argv[2]) : 10;
    int fps = argc > 3 ? atoi(argv[3]) : 30;
    int kbps = argc > 4 ? atoi(argv[4]) : 8000;

    /* The little cores (0-3) need ~20 ms per frame for the conversion at
     * the low clocks schedutil picks for this bursty load; A77/X cores
     * need 2-4 ms. */
    cpu_set_t big;
    CPU_ZERO(&big);
    for (int i = 4; i < 8; i++)
        CPU_SET(i, &big);
    sched_setaffinity(0, sizeof(big), &big);

    struct mircap *cap = mircap_open("/run/mir_socket", W, H);
    if (!cap)
        return 1;
    struct venc *enc = venc_open(W, H, fps, kbps * 1000);
    if (!enc)
        return 1;
    struct stats st = { .out = fopen(path, "wb") };
    if (!st.out) {
        perror(path);
        return 1;
    }

    /* Let the shell lay out the new monitor before the first frame. */
    struct timespec warm = { 2, 0 };
    nanosleep(&warm, NULL);

    uint64_t period = 1000000 / fps, start = now_us(), next = start;
    uint64_t t_grab = 0, t_conv = 0, worst_conv = 0;
    int submitted = 0, dropped = 0;
    while (now_us() - start < (uint64_t)seconds * 1000000) {
        int64_t wait = (int64_t)(next - now_us()) / 1000;
        struct pollfd p = { .fd = venc_fd(enc), .events = POLLIN | POLLOUT };
        poll(&p, 1, wait > 0 ? wait : 0);
        venc_drain(enc, on_output, &st);
        if (now_us() < next)
            continue;
        next += period;

        struct venc_frame f;
        if (!venc_get_input(enc, &f)) {
            dropped++;
            continue;
        }
        uint64_t t0 = now_us();
        const uint8_t *px;
        int stride;
        if (mircap_grab(cap, &px, &stride) < 0) {
            fprintf(stderr, "capture failed\n");
            break;
        }
        uint64_t t1 = now_us();
        rgbx_to_nv12(px, stride, W, H, f.y, f.uv, f.stride);
        mircap_unmap(cap);
        uint64_t t2 = now_us();
        t_grab += t1 - t0;
        t_conv += t2 - t1;
        if (t2 - t1 > worst_conv)
            worst_conv = t2 - t1;
        if (venc_submit(enc, &f, t0) == 0)
            submitted++;
    }
    /* Collect what is still in flight. */
    for (int i = 0; i < 20 && st.frames < submitted; i++) {
        struct pollfd p = { .fd = venc_fd(enc), .events = POLLIN };
        poll(&p, 1, 50);
        venc_drain(enc, on_output, &st);
    }
    double dt = (now_us() - start) / 1e6;

    printf("submitted %d, encoded %d (%d key), dropped %d in %.1f s: %.1f fps\n",
           submitted, st.frames, st.keyframes, dropped, dt, st.frames / dt);
    if (submitted)
        printf("per frame: grab+map %.2f ms, convert %.2f ms (worst %.2f)\n",
               t_grab / 1e3 / submitted, t_conv / 1e3 / submitted,
               worst_conv / 1e3);
    if (st.frames)
        printf("capture->encoded latency: avg %.1f ms, max %.1f ms; "
               "%.2f Mbit/s\n", st.lat_sum / 1e3 / st.frames,
               st.lat_max / 1e3, st.bytes * 8 / dt / 1e6);
    fclose(st.out);
    venc_close(enc);
    mircap_close(cap);
    return 0;
}
