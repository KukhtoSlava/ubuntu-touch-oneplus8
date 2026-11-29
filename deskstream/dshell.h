#ifndef DESKSTREAM_DSHELL_H
#define DESKSTREAM_DSHELL_H

/* Client side of the deskshell control protocol (../deskshell/protocol.h):
 * the desktop compositor renders, we get its frames and send it input. */
#include <stddef.h>
#include <stdint.h>

struct dshell;

/* Connects, asks for width x height at fps and waits (up to timeout_ms)
 * for the frame buffers. The shell may pick another size: see dshell_size. */
struct dshell *dshell_open(const char *path, int width, int height, int fps,
                           int timeout_ms);
void dshell_close(struct dshell *d);
int dshell_fd(struct dshell *d);
/* A message could not be delivered: drop this connection. */
int dshell_broken(struct dshell *d);
void dshell_size(struct dshell *d, int *width, int *height);

/* Reads what is there; for each new frame calls cb with its slot. Returns
 * -1 when the shell went away. */
int dshell_read(struct dshell *d, void (*cb)(void *ctx, int slot), void *ctx);
/* The frame's layout: DS_FMT_RGBX or DS_FMT_NV12 (../deskshell/protocol.h). */
int dshell_format(struct dshell *d);
/* RGBX: top row and stride (negative: rows are stored bottom-up). */
const uint8_t *dshell_frame(struct dshell *d, int slot, int *stride);
/* NV12: the Y and UV planes, top-down, `stride` bytes per row. */
void dshell_planes(struct dshell *d, int slot, const uint8_t **y, const uint8_t **uv,
                   int *stride);
void dshell_release(struct dshell *d, int slot);
void dshell_redraw(struct dshell *d);
/* The desktop's latest pointer shape (CSS) if it changed since the last
 * call, else NULL. */
const char *dshell_take_cursor(struct dshell *d);
/* Text an app copied, if any since the last call, else NULL (not
 * NUL-terminated: `len` bytes of UTF-8). */
const char *dshell_take_clipboard(struct dshell *d, size_t *len);
/* Called from dshell_read with each Opus packet of the apps' sound. */
void dshell_on_audio(struct dshell *d,
                     void (*cb)(void *ctx, const uint8_t *packet, size_t len), void *ctx);
/* Puts UTF-8 text on the apps' clipboard. */
void dshell_clipboard(struct dshell *d, const void *text, size_t len);

void dshell_move(struct dshell *d, int x, int y);
void dshell_button(struct dshell *d, int button, int pressed);
void dshell_wheel(struct dshell *d, int dx, int dy);
void dshell_key(struct dshell *d, int code, int pressed);
/* Start or raise an app by id (test bench). */
void dshell_launch(struct dshell *d, const char *app_id);

#endif
