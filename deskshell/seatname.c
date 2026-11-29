/*
 * Qt 6.10 clients create their keyboard and pointer only once the seat has
 * a name (wl_seat.name, since version 2); QtWaylandCompositor 5.15 never
 * sends it, so Qt 6 apps (Morph) got no input at all. Name every seat a
 * client binds, right when it binds it.
 */
#include <stdlib.h>
#include <string.h>
#include <wayland-server-core.h>

#include "seatname.h"

#define WL_SEAT_NAME_EVENT 1

static struct wl_listener client_created;

static void resource_created(struct wl_listener *l, void *data)
{
    struct wl_resource *r = data;
    (void)l;
    if (strcmp(wl_resource_get_class(r), "wl_seat") == 0 && wl_resource_get_version(r) >= 2)
        wl_resource_post_event(r, WL_SEAT_NAME_EVENT, "seat0");
}

static void client_destroyed(struct wl_listener *l, void *data)
{
    (void)data;
    struct wl_listener *block = l - 1; /* rl[0] (resource) and rl[1] (this) */
    wl_list_remove(&block[0].link);
    wl_list_remove(&block[1].link);
    free(block);
}

static void on_client_created(struct wl_listener *l, void *data)
{
    struct wl_client *client = data;
    (void)l;
    struct wl_listener *rl = calloc(2, sizeof(*rl));
    if (!rl)
        return;
    rl[0].notify = resource_created;
    wl_client_add_resource_created_listener(client, &rl[0]);
    /* Freed with the client (rl[1] tracks its destruction). */
    rl[1].notify = client_destroyed;
    wl_client_add_destroy_listener(client, &rl[1]);
}

void deskshell_name_seats(struct wl_display *display)
{
    client_created.notify = on_client_created;
    wl_display_add_client_created_listener(display, &client_created);
}

/* wl_keyboard.modifiers to every keyboard of one client. QtWayland's
 * compositor only tracks modifiers for key events that come from a real
 * platform keyboard; ours are synthesized, so the shell says them itself. */
struct mods_args {
    uint32_t serial, depressed, latched, locked, group;
};

static enum wl_iterator_result send_mods(struct wl_resource *r, void *data)
{
    const struct mods_args *m = data;
    if (strcmp(wl_resource_get_class(r), "wl_keyboard") == 0)
        wl_resource_post_event(r, 4 /* WL_KEYBOARD_MODIFIERS */, m->serial, m->depressed,
                               m->latched, m->locked, m->group);
    return WL_ITERATOR_CONTINUE;
}

void deskshell_send_modifiers(struct wl_client *client, uint32_t depressed, uint32_t latched,
                              uint32_t locked, uint32_t group)
{
    if (!client)
        return;
    struct mods_args m = { wl_display_next_serial(wl_client_get_display(client)), depressed,
                           latched, locked, group };
    wl_client_for_each_resource(client, send_mods, &m);
}

struct has_args {
    const char *iface;
    int found;
};

static enum wl_iterator_result find_iface(struct wl_resource *r, void *data)
{
    struct has_args *h = data;
    if (strcmp(wl_resource_get_class(r), h->iface) == 0) {
        h->found = 1;
        return WL_ITERATOR_STOP;
    }
    return WL_ITERATOR_CONTINUE;
}

int deskshell_client_has(struct wl_client *client, const char *iface)
{
    struct has_args h = { iface, 0 };
    if (client)
        wl_client_for_each_resource(client, find_iface, &h);
    return h.found;
}
