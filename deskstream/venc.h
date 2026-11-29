/* H.264 encoding on the Venus hardware encoder (msm_vidc V4L2 driver). */
#ifndef DESKSTREAM_VENC_H
#define DESKSTREAM_VENC_H

#include <stddef.h>
#include <stdint.h>

struct venc;

/* One raw input frame: NV12 with the luma plane at y, chroma at uv. */
struct venc_frame {
    int index;
    uint8_t *y, *uv;
    int stride;
};

typedef void (*venc_output_cb)(void *ctx, const uint8_t *data, size_t len,
                               int keyframe, uint64_t ts_us);

struct venc *venc_open(int width, int height, int fps, int bitrate);
void venc_close(struct venc *e);

/* Pollable fd: POLLIN when encoded data or a free input buffer is ready. */
int venc_fd(struct venc *e);

/* A free input buffer to fill, or 0 when all are queued in the encoder. */
int venc_get_input(struct venc *e, struct venc_frame *f);
int venc_submit(struct venc *e, const struct venc_frame *f, uint64_t ts_us);

/* Reclaim finished input buffers and hand encoded frames to cb. */
int venc_drain(struct venc *e, venc_output_cb cb, void *ctx);

void venc_request_keyframe(struct venc *e);
void venc_set_bitrate(struct venc *e, int bitrate);

#endif
