/*
 * H.264 encoding on the Venus hardware encoder (msm_vidc).
 *
 * Driver quirks this code relies on (see tools/venc-test.py for the probe):
 *  - only V4L2_MEMORY_USERPTR, with the buffer's dma-buf fd in
 *    planes[i].reserved[0] (and m.userptr); buffers come from ION;
 *  - no S_PARM: frame/operating rate are Q16 vendor controls;
 *  - NV12 rows are aligned to 512, the scanline count is reported in
 *    plane_fmt[0].reserved[0] by G_FMT.
 */
#include "venc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <linux/videodev2.h>

#define NBUF_IN 4
#define NBUF_OUT 4
#define MAX_PLANES 2

#define VIDC_BASE (V4L2_CTRL_CLASS_MPEG | 0x2000)
#define CID_REQUEST_IFRAME (VIDC_BASE + 8)
#define CID_OPERATING_RATE (VIDC_BASE + 53)
#define CID_LOWLATENCY (VIDC_BASE + 56)
#define CID_COLOR_SPACE (VIDC_BASE + 60)
#define CID_FULL_RANGE (VIDC_BASE + 61)
#define CID_TRANSFER_CHARS (VIDC_BASE + 62)
#define CID_MATRIX_COEFFS (VIDC_BASE + 63)
#define CID_FRAME_RATE (VIDC_BASE + 119)

/* ION (legacy msm uapi, not in the sysroot). */
struct ion_allocation_data {
    uint64_t len;
    uint32_t heap_id_mask;
    uint32_t flags;
    uint32_t fd;
    uint32_t unused;
};
#define ION_IOC_ALLOC _IOWR('I', 0, struct ion_allocation_data)
#define ION_SYSTEM_HEAP (1u << 25)

struct ionbuf {
    int fd;
    size_t len;
    uint8_t *map;
};

struct venc {
    int dev, ion;
    int width, height, fps;
    int stride, scanlines;
    int nplanes_in, nplanes_out;
    size_t size_in[MAX_PLANES], size_out[MAX_PLANES];
    struct ionbuf in[NBUF_IN][MAX_PLANES], out[NBUF_OUT][MAX_PLANES];
    int nin, nout;
    int in_free[NBUF_IN];
    int nfree;
};

static size_t align(size_t x, size_t a)
{
    return (x + a - 1) / a * a;
}

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do
        r = ioctl(fd, req, arg);
    while (r < 0 && errno == EINTR);
    return r;
}

static int set_ctrl(struct venc *e, uint32_t id, int32_t val, const char *name)
{
    struct v4l2_control c = { .id = id, .value = val };
    if (xioctl(e->dev, VIDIOC_S_CTRL, &c) < 0) {
        fprintf(stderr, "venc: control %s failed: %s\n", name, strerror(errno));
        return -1;
    }
    return 0;
}

static int ion_alloc(int ion, size_t len, struct ionbuf *b)
{
    struct ion_allocation_data a = {
        .len = align(len, 4096),
        .heap_id_mask = ION_SYSTEM_HEAP,
    };
    if (xioctl(ion, ION_IOC_ALLOC, &a) < 0)
        return -1;
    b->fd = a.fd;
    b->len = a.len;
    b->map = mmap(NULL, b->len, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0);
    if (b->map == MAP_FAILED) {
        close(b->fd);
        return -1;
    }
    return 0;
}

static int set_format(struct venc *e, uint32_t type, uint32_t fourcc,
                      int *nplanes, size_t *sizes)
{
    struct v4l2_format f = { .type = type };
    f.fmt.pix_mp.width = e->width;
    f.fmt.pix_mp.height = e->height;
    f.fmt.pix_mp.pixelformat = fourcc;
    if (xioctl(e->dev, VIDIOC_S_FMT, &f) < 0)
        return -1;
    memset(&f, 0, sizeof(f));
    f.type = type;
    if (xioctl(e->dev, VIDIOC_G_FMT, &f) < 0)
        return -1;
    *nplanes = f.fmt.pix_mp.num_planes;
    if (*nplanes > MAX_PLANES)
        *nplanes = MAX_PLANES;
    for (int i = 0; i < *nplanes; i++)
        sizes[i] = f.fmt.pix_mp.plane_fmt[i].sizeimage;
    if (type == V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE) {
        e->stride = f.fmt.pix_mp.plane_fmt[0].bytesperline;
        e->scanlines = f.fmt.pix_mp.plane_fmt[0].reserved[0];
        if (!e->scanlines)
            e->scanlines = align(e->height, 32);
    }
    return 0;
}

static int qbuf(struct venc *e, uint32_t type, int index, int bytesused,
                uint64_t ts_us)
{
    int out = type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    int np = out ? e->nplanes_out : e->nplanes_in;
    struct ionbuf *bufs = out ? e->out[index] : e->in[index];
    struct v4l2_plane planes[MAX_PLANES] = { 0 };
    for (int j = 0; j < np; j++) {
        planes[j].length = bufs[j].len;
        planes[j].m.userptr = bufs[j].fd;
        planes[j].reserved[0] = bufs[j].fd;
        planes[j].bytesused = j == 0 ? bytesused : 0;
    }
    struct v4l2_buffer b = {
        .index = index,
        .type = type,
        .memory = V4L2_MEMORY_USERPTR,
        .length = np,
        .m.planes = planes,
    };
    b.timestamp.tv_sec = ts_us / 1000000;
    b.timestamp.tv_usec = ts_us % 1000000;
    return xioctl(e->dev, VIDIOC_QBUF, &b);
}

struct venc *venc_open(int width, int height, int fps, int bitrate)
{
    struct venc *e = calloc(1, sizeof(*e));
    e->width = width;
    e->height = height;
    e->fps = fps;
    e->ion = open("/dev/ion", O_RDONLY | O_CLOEXEC);
    e->dev = open("/dev/video/venus_enc", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (e->ion < 0 || e->dev < 0) {
        fprintf(stderr, "venc: open: %s\n", strerror(errno));
        goto fail;
    }

    /* Bitstream (capture) format first, then the raw (output) format. */
    if (set_format(e, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, V4L2_PIX_FMT_H264,
                   &e->nplanes_out, e->size_out) < 0 ||
        set_format(e, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, V4L2_PIX_FMT_NV12,
                   &e->nplanes_in, e->size_in) < 0) {
        fprintf(stderr, "venc: format: %s\n", strerror(errno));
        goto fail;
    }

    set_ctrl(e, CID_FRAME_RATE, fps << 16, "frame rate");
    set_ctrl(e, CID_OPERATING_RATE, fps << 16, "operating rate");
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_BITRATE_MODE,
             V4L2_MPEG_VIDEO_BITRATE_MODE_VBR, "rate control");
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_BITRATE, bitrate, "bitrate");
    /* Long GOP: viewers that join or lose data ask for a keyframe. */
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_GOP_SIZE, fps * 10, "gop");
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_B_FRAMES, 0, "b-frames");
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_H264_PROFILE,
             V4L2_MPEG_VIDEO_H264_PROFILE_HIGH, "profile");
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_PREPEND_SPSPPS_TO_IDR, 1, "sps/pps on idr");
    set_ctrl(e, CID_LOWLATENCY, 1, "low latency");
    /* BT.709 limited range, written to the VUI so decoders agree with
     * the conversion in convert.c. */
    set_ctrl(e, CID_COLOR_SPACE, 1, "colour primaries");
    set_ctrl(e, CID_TRANSFER_CHARS, 1, "transfer");
    set_ctrl(e, CID_MATRIX_COEFFS, 1, "matrix");
    set_ctrl(e, CID_FULL_RANGE, 0, "range");

    struct v4l2_requestbuffers rb = {
        .count = NBUF_OUT,
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE,
        .memory = V4L2_MEMORY_USERPTR,
    };
    if (xioctl(e->dev, VIDIOC_REQBUFS, &rb) < 0)
        goto fail_errno;
    e->nout = rb.count > NBUF_OUT ? NBUF_OUT : rb.count;
    rb = (struct v4l2_requestbuffers){
        .count = NBUF_IN,
        .type = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE,
        .memory = V4L2_MEMORY_USERPTR,
    };
    if (xioctl(e->dev, VIDIOC_REQBUFS, &rb) < 0)
        goto fail_errno;
    e->nin = rb.count > NBUF_IN ? NBUF_IN : rb.count;

    for (int i = 0; i < e->nout; i++)
        for (int j = 0; j < e->nplanes_out; j++)
            if (ion_alloc(e->ion, e->size_out[j], &e->out[i][j]) < 0)
                goto fail_errno;
    for (int i = 0; i < e->nin; i++) {
        for (int j = 0; j < e->nplanes_in; j++)
            if (ion_alloc(e->ion, e->size_in[j], &e->in[i][j]) < 0)
                goto fail_errno;
        e->in_free[e->nfree++] = i;
    }

    for (int i = 0; i < e->nout; i++)
        if (qbuf(e, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, i, 0, 0) < 0)
            goto fail_errno;
    int t = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
    if (xioctl(e->dev, VIDIOC_STREAMON, &t) < 0)
        goto fail_errno;
    t = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
    if (xioctl(e->dev, VIDIOC_STREAMON, &t) < 0)
        goto fail_errno;

    fprintf(stderr, "venc: %dx%d@%d %d kbit/s, nv12 stride %d scanlines %d, "
            "%d+%d buffers\n", width, height, fps, bitrate / 1000, e->stride,
            e->scanlines, e->nin, e->nout);
    return e;

fail_errno:
    fprintf(stderr, "venc: setup: %s\n", strerror(errno));
fail:
    venc_close(e);
    return NULL;
}

void venc_close(struct venc *e)
{
    if (!e)
        return;
    if (e->dev >= 0) {
        int t = V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE;
        xioctl(e->dev, VIDIOC_STREAMOFF, &t);
        t = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
        xioctl(e->dev, VIDIOC_STREAMOFF, &t);
        close(e->dev);
    }
    for (int i = 0; i < NBUF_IN; i++)
        for (int j = 0; j < MAX_PLANES; j++)
            if (e->in[i][j].map) {
                munmap(e->in[i][j].map, e->in[i][j].len);
                close(e->in[i][j].fd);
            }
    for (int i = 0; i < NBUF_OUT; i++)
        for (int j = 0; j < MAX_PLANES; j++)
            if (e->out[i][j].map) {
                munmap(e->out[i][j].map, e->out[i][j].len);
                close(e->out[i][j].fd);
            }
    if (e->ion >= 0)
        close(e->ion);
    free(e);
}

int venc_fd(struct venc *e)
{
    return e->dev;
}

int venc_get_input(struct venc *e, struct venc_frame *f)
{
    if (!e->nfree)
        return 0;
    int i = e->in_free[--e->nfree];
    f->index = i;
    f->y = e->in[i][0].map;
    f->uv = f->y + (size_t)e->stride * e->scanlines;
    f->stride = e->stride;
    return 1;
}

int venc_submit(struct venc *e, const struct venc_frame *f, uint64_t ts_us)
{
    if (qbuf(e, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, f->index, e->size_in[0],
             ts_us) < 0) {
        fprintf(stderr, "venc: qbuf: %s\n", strerror(errno));
        e->in_free[e->nfree++] = f->index;
        return -1;
    }
    return 0;
}

static int dqbuf(struct venc *e, uint32_t type, struct v4l2_buffer *b,
                 struct v4l2_plane *planes)
{
    memset(b, 0, sizeof(*b));
    memset(planes, 0, sizeof(*planes) * MAX_PLANES);
    b->type = type;
    b->memory = V4L2_MEMORY_USERPTR;
    b->length = type == V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE ? e->nplanes_out
                                                           : e->nplanes_in;
    b->m.planes = planes;
    return xioctl(e->dev, VIDIOC_DQBUF, b);
}

int venc_drain(struct venc *e, venc_output_cb cb, void *ctx)
{
    struct v4l2_buffer b;
    struct v4l2_plane planes[MAX_PLANES];
    int n = 0;

    while (dqbuf(e, V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE, &b, planes) == 0)
        e->in_free[e->nfree++] = b.index;

    while (dqbuf(e, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, &b, planes) == 0) {
        uint32_t len = planes[0].bytesused, off = planes[0].data_offset;
        if (len > off) {
            uint64_t ts = b.timestamp.tv_sec * 1000000ull + b.timestamp.tv_usec;
            cb(ctx, e->out[b.index][0].map + off, len - off,
               !!(b.flags & V4L2_BUF_FLAG_KEYFRAME), ts);
            n++;
        }
        if (qbuf(e, V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, b.index, 0, 0) < 0)
            fprintf(stderr, "venc: requeue: %s\n", strerror(errno));
    }
    return n;
}

void venc_request_keyframe(struct venc *e)
{
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_FORCE_KEY_FRAME, 1, "keyframe");
}

void venc_set_bitrate(struct venc *e, int bitrate)
{
    set_ctrl(e, V4L2_CID_MPEG_VIDEO_BITRATE, bitrate, "bitrate");
}
