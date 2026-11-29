/* convert-bench: where does the RGB->NV12 time go (source vs destination
 * memory)? Run as root with the virtual output available. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "convert.h"
#include "mircap.h"
#include "venc.h"

#define W 1920
#define H 1080
#define N 20

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

int main(void)
{
    struct mircap *cap = mircap_open("/run/mir_socket", W, H);
    struct venc *enc = venc_open(W, H, 30, 8000000);
    if (!cap || !enc)
        return 1;
    const uint8_t *px;
    int stride;
    if (mircap_grab(cap, &px, &stride) < 0)
        return 1;
    struct venc_frame f;
    venc_get_input(enc, &f);

    uint8_t *rgb = aligned_alloc(64, (size_t)stride * H);
    uint8_t *nv = aligned_alloc(64, (size_t)f.stride * 1536 * 3 / 2);
    double t;

    t = now_ms();
    for (int i = 0; i < N; i++)
        memcpy(rgb, px, (size_t)stride * H);
    printf("memcpy gralloc -> malloc: %.2f ms\n", (now_ms() - t) / N);

    t = now_ms();
    for (int i = 0; i < N; i++)
        rgbx_to_nv12(px, stride, W, H, f.y, f.uv, f.stride);
    printf("convert gralloc -> ion:   %.2f ms\n", (now_ms() - t) / N);

    t = now_ms();
    for (int i = 0; i < N; i++)
        rgbx_to_nv12(rgb, stride, W, H, f.y, f.uv, f.stride);
    printf("convert malloc  -> ion:   %.2f ms\n", (now_ms() - t) / N);

    t = now_ms();
    for (int i = 0; i < N; i++)
        rgbx_to_nv12(px, stride, W, H, nv, nv + (size_t)f.stride * 1536, f.stride);
    printf("convert gralloc -> malloc: %.2f ms\n", (now_ms() - t) / N);

    t = now_ms();
    for (int i = 0; i < N; i++)
        rgbx_to_nv12(rgb, stride, W, H, nv, nv + (size_t)f.stride * 1536, f.stride);
    printf("convert malloc  -> malloc: %.2f ms\n", (now_ms() - t) / N);

    t = now_ms();
    for (int i = 0; i < N; i++)
        memcpy(f.y, nv, (size_t)f.stride * 1536 * 3 / 2);
    printf("memcpy malloc -> ion:     %.2f ms\n", (now_ms() - t) / N);

    mircap_unmap(cap);
    venc_close(enc);
    mircap_close(cap);
    return 0;
}
