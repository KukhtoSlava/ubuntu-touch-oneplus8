/*
 * capture-probe: bring up Mir's virtual output by screencasting an
 * off-screen region of the system compositor, capture frames into
 * client-allocated buffers and report timing and buffer layout.
 *
 * Usage (root): capture-probe [frames] [out.rgba]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <mir_toolkit/mir_client_library.h>
#include <mir_toolkit/mir_screencast.h>
#include <mir_toolkit/mir_buffer.h>
#include <mir_toolkit/mir_native_buffer.h>

#define W 1920
#define H 1080
#define NBUF 3

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

int main(int argc, char **argv)
{
    int frames = argc > 1 ? atoi(argv[1]) : 120;
    const char *out = argc > 2 ? argv[2] : NULL;

    MirConnection *c = mir_connect_sync("/run/mir_socket", "capture-probe");
    if (!mir_connection_is_valid(c)) {
        fprintf(stderr, "connect: %s\n", mir_connection_get_error_message(c));
        return 1;
    }

    /* Right of the phone panel (1080 wide): intersects no real output,
     * so the compositor creates the virtual one for us. */
    MirRectangle region = { 1080, 0, W, H };
    MirScreencastSpec *spec = mir_create_screencast_spec(c);
    mir_screencast_spec_set_width(spec, W);
    mir_screencast_spec_set_height(spec, H);
    mir_screencast_spec_set_pixel_format(spec, mir_pixel_format_abgr_8888);
    mir_screencast_spec_set_capture_region(spec, &region);
    mir_screencast_spec_set_number_of_buffers(spec, 0);
    MirScreencast *sc = mir_screencast_create_sync(spec);
    mir_screencast_spec_release(spec);
    if (!mir_screencast_is_valid(sc)) {
        fprintf(stderr, "screencast: %s\n", mir_screencast_get_error_message(sc));
        return 1;
    }

    MirBuffer *buf[NBUF];
    for (int i = 0; i < NBUF; i++) {
        buf[i] = mir_connection_allocate_buffer_sync(c, W, H, mir_pixel_format_abgr_8888);
        if (!mir_buffer_is_valid(buf[i])) {
            fprintf(stderr, "alloc: %s\n", mir_buffer_get_error_message(buf[i]));
            return 1;
        }
        MirBufferPackage *p = mir_buffer_get_buffer_package(buf[i]);
        if (p) {
            printf("buf%d: %dx%d stride %d fds %d:", i, p->width, p->height,
                   p->stride, p->fd_items);
            for (int k = 0; k < p->fd_items; k++)
                printf(" %d", p->fd[k]);
            printf(" data %d:", p->data_items);
            for (int k = 0; k < p->data_items; k++)
                printf(" %d", p->data[k]);
            printf(" flags 0x%x\n", p->flags);
        }
    }

    /* Give the shell time to notice the new output and draw on it. */
    sleep(3);

    double t0 = now_ms(), worst = 0;
    int fails = 0;
    for (int f = 0; f < frames; f++) {
        double t = now_ms();
        if (mir_screencast_capture_to_buffer_sync(sc, buf[f % NBUF]) != mir_screencast_success)
            fails++;
        t = now_ms() - t;
        if (t > worst)
            worst = t;
    }
    double dt = now_ms() - t0;
    printf("%d captures in %.0f ms: %.1f fps, worst %.1f ms, %d failed\n",
           frames, dt, frames * 1e3 / dt, worst, fails);

    MirGraphicsRegion r;
    MirBufferLayout layout;
    double tm = now_ms();
    if (mir_buffer_map(buf[(frames - 1) % NBUF], &r, &layout)) {
        tm = now_ms() - tm;
        printf("map: %dx%d stride %d layout %d in %.2f ms\n",
               r.width, r.height, r.stride, layout, tm);
        /* Cost of one CPU pass over the frame (what a CPU colour
         * conversion would at least have to pay). */
        double tr = now_ms();
        unsigned long sum = 0;
        for (int y = 0; y < r.height; y++) {
            const unsigned *row = (const unsigned *)(r.vaddr + y * r.stride);
            for (int x = 0; x < r.width; x++)
                sum += row[x] & 0xff;
        }
        printf("read pass: %.2f ms (sum %lu)\n", now_ms() - tr, sum);
        if (out) {
            FILE *fo = fopen(out, "wb");
            for (int y = 0; y < r.height; y++)
                fwrite(r.vaddr + y * r.stride, 4, r.width, fo);
            fclose(fo);
        }
        mir_buffer_unmap(buf[(frames - 1) % NBUF]);
    } else {
        printf("map failed\n");
    }

    for (int i = 0; i < NBUF; i++)
        mir_buffer_release(buf[i]);
    mir_screencast_release_sync(sc);
    mir_connection_release(c);
    return 0;
}
