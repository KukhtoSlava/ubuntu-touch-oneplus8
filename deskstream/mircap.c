/*
 * Capturing the virtual desktop output from the Mir system compositor
 * (lomiri-system-compositor, mirclient API of Mir 1.8).
 *
 * Mir's CompositingScreencast creates a virtual display when the capture
 * region intersects no connected output; the nested shell sees it as a new
 * monitor and draws a desktop there. The output lives as long as the
 * screencast that created it.
 *
 * The android platform has one virtual output for everybody: a screencast
 * that intersects it just uses it, and whoever created it switches it off
 * when done, even if others still use it, while a user that comes along
 * after the creator left keeps it connected with nobody to switch it off.
 * Then the shell keeps a desktop nobody sees and opens apps there. So we
 * always create it ourselves: an "owner" screencast at a region right of
 * every connected output (the virtual one included) forces a fresh enable;
 * the platform places the output where its layout policy says, which we
 * look up and capture with a second screencast. Releasing the owner last
 * switches the output off for sure.
 */
#include <time.h>
#include "mircap.h"

#include <stdio.h>
#include <stdlib.h>
#include <mir_toolkit/mir_client_library.h>
#include <mir_toolkit/mir_screencast.h>
#include <mir_toolkit/mir_buffer.h>
#include <mir_toolkit/mir_display_configuration.h>

#define NBUF 2

struct mircap {
    MirConnection *conn;
    MirScreencast *owner;
    MirScreencast *sc;
    MirBuffer *buf[NBUF];
    int next;
    MirBuffer *mapped;
    int x, y;
};

static int layout_of(MirConnection *conn, int physical_only, int *x, int *y,
                     int *width, int *height);

static MirScreencast *screencast(MirConnection *conn, int x, int y, int width,
                                 int height, int out_width, int out_height)
{
    MirRectangle region = { x, y, width, height };
    MirScreencastSpec *spec = mir_create_screencast_spec(conn);
    mir_screencast_spec_set_width(spec, out_width);
    mir_screencast_spec_set_height(spec, out_height);
    mir_screencast_spec_set_pixel_format(spec, mir_pixel_format_abgr_8888);
    mir_screencast_spec_set_capture_region(spec, &region);
    /* We capture into our own buffers, the screencast needs none. */
    mir_screencast_spec_set_number_of_buffers(spec, 0);
    MirScreencast *sc = mir_screencast_create_sync(spec);
    mir_screencast_spec_release(spec);
    if (!mir_screencast_is_valid(sc)) {
        fprintf(stderr, "mircap: screencast: %s\n", mir_screencast_get_error_message(sc));
        mir_screencast_release_sync(sc);
        return NULL;
    }
    return sc;
}

/* Position of the connected virtual output of the given size (-1: any). */
static int find_virtual(MirConnection *conn, int width, int height, int *x, int *y)
{
    MirDisplayConfig *conf = mir_connection_create_display_configuration(conn);
    if (!conf)
        return -1;
    int found = -1;
    for (int i = 0; i < mir_display_config_get_num_outputs(conf); i++) {
        MirOutput const *o = mir_display_config_get_output(conf, i);
        MirOutputMode const *m = mir_output_get_current_mode(o);
        if (mir_output_get_type(o) != mir_output_type_virtual || !m ||
            mir_output_get_connection_state(o) != mir_output_connection_state_connected ||
            (width >= 0 && (mir_output_mode_get_width(m) != width ||
                            mir_output_mode_get_height(m) != height)))
            continue;
        *x = mir_output_get_position_x(o);
        *y = mir_output_get_position_y(o);
        found = 0;
    }
    mir_display_config_release(conf);
    return found;
}

struct mircap *mircap_open(const char *socket, int width, int height)
{
    struct mircap *c = calloc(1, sizeof(*c));
    c->conn = mir_connect_sync(socket, "deskstream");
    if (!mir_connection_is_valid(c->conn)) {
        fprintf(stderr, "mircap: connect: %s\n",
                mir_connection_get_error_message(c->conn));
        goto fail;
    }

    int lx, ly, lw, lh;
    if (layout_of(c->conn, 0, &lx, &ly, &lw, &lh) < 0)
        goto fail;
    c->owner = screencast(c->conn, lx + lw, 0, width, height, 16, 16);
    if (!c->owner)
        goto fail;
    /* The platform applies the new output asynchronously. */
    int found = -1;
    for (int i = 0; i < 40 && found < 0; i++) {
        found = find_virtual(c->conn, width, height, &c->x, &c->y);
        if (found < 0)
            nanosleep(&(struct timespec){ 0, 50000000 }, NULL);
    }
    if (found < 0) {
        fprintf(stderr, "mircap: the virtual output did not appear\n");
        goto fail;
    }
    c->sc = screencast(c->conn, c->x, c->y, width, height, width, height);
    if (!c->sc)
        goto fail;

    for (int i = 0; i < NBUF; i++) {
        c->buf[i] = mir_connection_allocate_buffer_sync(
            c->conn, width, height, mir_pixel_format_abgr_8888);
        if (!mir_buffer_is_valid(c->buf[i])) {
            fprintf(stderr, "mircap: buffer: %s\n",
                    mir_buffer_get_error_message(c->buf[i]));
            goto fail;
        }
    }
    return c;

fail:
    mircap_close(c);
    return NULL;
}

int mircap_clear_virtual(const char *socket, int width, int height)
{
    MirConnection *conn = mir_connect_sync(socket, "deskstream");
    int ret = -1;
    if (mir_connection_is_valid(conn)) {
        int lx, ly, lw, lh, vx, vy;
        if (find_virtual(conn, -1, -1, &vx, &vy) != 0) {
            ret = 0; /* nothing left over */
        } else if (layout_of(conn, 0, &lx, &ly, &lw, &lh) == 0) {
            /* Create and drop an owner: its release switches the shared
             * virtual output off, whoever left it on. Real desktop size:
             * the shell briefly lays out a desktop on it, and a tiny one
             * made it spin. */
            MirScreencast *sc = screencast(conn, lx + lw, 0, width, height, 16, 16);
            if (sc) {
                mir_screencast_release_sync(sc);
                ret = 0;
            }
        }
    }
    mir_connection_release(conn);
    return ret;
}

void mircap_close(struct mircap *c)
{
    if (!c)
        return;
    mircap_unmap(c);
    for (int i = 0; i < NBUF; i++)
        if (c->buf[i])
            mir_buffer_release(c->buf[i]);
    if (c->sc)
        mir_screencast_release_sync(c->sc);
    /* Last: this switches the virtual output off. */
    if (c->owner)
        mir_screencast_release_sync(c->owner);
    if (c->conn)
        mir_connection_release(c->conn);
    free(c);
}

int mircap_grab(struct mircap *c, const uint8_t **pixels, int *stride)
{
    mircap_unmap(c);
    MirBuffer *b = c->buf[c->next];
    c->next = (c->next + 1) % NBUF;
    if (mir_screencast_capture_to_buffer_sync(c->sc, b) != mir_screencast_success)
        return -1;
    MirGraphicsRegion r;
    MirBufferLayout layout;
    if (!mir_buffer_map(b, &r, &layout))
        return -1;
    c->mapped = b;
    *pixels = (const uint8_t *)r.vaddr;
    *stride = r.stride;
    return 0;
}

void mircap_unmap(struct mircap *c)
{
    if (c->mapped) {
        mir_buffer_unmap(c->mapped);
        c->mapped = NULL;
    }
}

static int layout_of(MirConnection *conn, int physical_only, int *x, int *y,
                     int *width, int *height)
{
    MirDisplayConfig *conf = mir_connection_create_display_configuration(conn);
    if (!conf)
        return -1;
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
    for (int i = 0; i < mir_display_config_get_num_outputs(conf); i++) {
        MirOutput const *o = mir_display_config_get_output(conf, i);
        MirOutputMode const *m = mir_output_get_current_mode(o);
        if (mir_output_get_connection_state(o) != mir_output_connection_state_connected ||
            !mir_output_is_enabled(o) || !m ||
            (physical_only && mir_output_get_type(o) == mir_output_type_virtual))
            continue;
        int ox = mir_output_get_position_x(o), oy = mir_output_get_position_y(o);
        int ow = mir_output_mode_get_width(m), oh = mir_output_mode_get_height(m);
        if (ox < x0) x0 = ox;
        if (oy < y0) y0 = oy;
        if (ox + ow > x1) x1 = ox + ow;
        if (oy + oh > y1) y1 = oy + oh;
    }
    mir_display_config_release(conf);
    if (x1 <= x0 || y1 <= y0)
        return -1;
    *x = x0;
    *y = y0;
    *width = x1 - x0;
    *height = y1 - y0;
    return 0;
}

int mircap_layout(struct mircap *c, int *x, int *y, int *width, int *height)
{
    return layout_of(c->conn, 0, x, y, width, height);
}

int mircap_position(struct mircap *c, int *x, int *y)
{
    *x = c->x;
    *y = c->y;
    return 0;
}
