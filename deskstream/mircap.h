/* Capturing the virtual desktop output from the Mir system compositor. */
#ifndef DESKSTREAM_MIRCAP_H
#define DESKSTREAM_MIRCAP_H

#include <stdint.h>

struct mircap;

/* Bring up the virtual desktop output (width x height) and capture it.
 * The shell sees it as a second monitor while this is open. */
struct mircap *mircap_open(const char *socket, int width, int height);
/* Switch off a virtual output left behind by others (see mircap.c). */
int mircap_clear_virtual(const char *socket, int width, int height);
void mircap_close(struct mircap *c);

/* Capture a frame and map it for reading (bytes R,G,B,X per pixel). The
 * pointer stays valid until mircap_unmap(). */
int mircap_grab(struct mircap *c, const uint8_t **pixels, int *stride);
void mircap_unmap(struct mircap *c);

/* Bounding box of all connected outputs (where Mir maps absolute pointer
 * devices). */
int mircap_layout(struct mircap *c, int *x, int *y, int *width, int *height);
/* Where the platform put the virtual output. */
int mircap_position(struct mircap *c, int *x, int *y);

#endif
