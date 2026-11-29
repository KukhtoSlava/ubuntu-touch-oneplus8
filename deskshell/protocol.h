/*
 * deskshell control protocol: the desktop compositor (deskshell, phone user)
 * and the streamer (deskstream, root) over a unix socket,
 * $XDG_RUNTIME_DIR/deskshell-control.
 *
 * Every message: u32 length of what follows (type + payload), u8 type,
 * payload, little endian. Frames travel through shared memory: deskshell
 * sends BUFFERS once with a memfd (SCM_RIGHTS) holding `slots` frames;
 * FRAME says which slot is ready; the streamer hands it back with RELEASE.
 * Slot formats:
 *   DS_FMT_RGBX  height * stride bytes, R,G,B,X, rows bottom-up
 *   DS_FMT_NV12  converted on the GPU (BT.709 limited range): Y plane
 *                height * stride, then interleaved UV height/2 * stride,
 *                rows top-down, stride == width
 */
#ifndef DESKSHELL_PROTOCOL_H
#define DESKSHELL_PROTOCOL_H

#include <stdint.h>

#define DS_SOCKET_NAME "deskshell-control"

enum ds_msg {
    /* streamer -> shell */
    DS_HELLO = 1,   /* u16 width, u16 height, u8 fps: start drawing frames */
    DS_BYE = 2,     /* stop drawing (nobody watches) */
    DS_MOVE = 3,    /* i16 x, i16 y: pointer, desktop pixels */
    DS_BUTTON = 4,  /* u8 button (0 left, 1 middle, 2 right), u8 pressed */
    DS_WHEEL = 5,   /* i8 dx, i8 dy: notches */
    DS_KEY = 6,     /* u16 evdev code, u8 pressed */
    DS_RELEASE = 7, /* u8 slot */
    DS_REDRAW = 8,  /* send a frame even if nothing changed */
    DS_TEXT = 9,    /* utf-8 text to type (on-screen keyboards) */
    DS_LAUNCH = 10, /* utf-8 app id: start or raise it, as a dock click does
                       (used by the test bench) */
    DS_CLIPBOARD = 11, /* utf-8 text: put it on the apps' clipboard (the
                          viewer's computer copied it) */
    /* shell -> streamer */
    DS_BUFFERS = 64, /* u16 width, u16 height, u32 stride, u8 slots,
                        u8 format (absent: RGBX) + fd */
    DS_FRAME = 65,   /* u8 slot, u32 sequence */
    DS_CURSOR = 66,  /* utf-8 CSS cursor value for the viewer's pointer:
                        a name ("text", "ew-resize", "none") or
                        "url(data:image/png;base64,...) X Y, default" */
    DS_CLIPBOARD_CHANGED = 67, /* utf-8 text an app copied */
    DS_AUDIO = 68,   /* one Opus packet: 20 ms of the apps' sound, 48 kHz
                        stereo (none while silent) */
};

enum ds_format { DS_FMT_RGBX = 0, DS_FMT_NV12 = 1 };

#define DS_MAX_MSG 65536

#endif
