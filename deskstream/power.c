#include "power.h"

#include <dbus/dbus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

#define DEST "com.lomiri.Repowerd"
#define PATH "/com/lomiri/Repowerd"
#define IFACE "com.lomiri.Repowerd"
#define SYS_STATE_ACTIVE 1

/* Nothing here waits for repowerd: deskstream has one event loop (video,
 * input, HTTPS), and a slow or missing repowerd must not stall it. The
 * request goes out at once; its answer (the cookie) is picked up when the
 * hold ends. Closing our connection ends the hold anyway. */
struct power_hold {
    DBusConnection *conn;
    DBusPendingCall *pending;
};

struct power_hold *power_hold(const char *name)
{
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *conn = dbus_bus_get_private(DBUS_BUS_SYSTEM, &err);
    if (!conn) {
        syslog(LOG_WARNING, "power: system bus: %s", err.message);
        dbus_error_free(&err);
        return NULL;
    }
    dbus_connection_set_exit_on_disconnect(conn, FALSE);
    DBusMessage *m = dbus_message_new_method_call(DEST, PATH, IFACE, "requestSysState");
    dbus_int32_t state = SYS_STATE_ACTIVE;
    dbus_message_append_args(m, DBUS_TYPE_STRING, &name, DBUS_TYPE_INT32, &state,
                             DBUS_TYPE_INVALID);
    struct power_hold *h = calloc(1, sizeof(*h));
    h->conn = conn;
    if (!dbus_connection_send_with_reply(conn, m, &h->pending, 3000) || !h->pending)
        syslog(LOG_WARNING, "power: requestSysState not sent");
    dbus_message_unref(m);
    dbus_connection_flush(conn);
    syslog(LOG_NOTICE, "power: keeping the phone awake");
    return h;
}

void power_release(struct power_hold *h)
{
    if (!h)
        return;
    /* Read what arrived meanwhile (no waiting) for the cookie. */
    dbus_connection_read_write(h->conn, 0);
    while (dbus_connection_dispatch(h->conn) == DBUS_DISPATCH_DATA_REMAINS) {}
    DBusMessage *r = h->pending && dbus_pending_call_get_completed(h->pending)
                         ? dbus_pending_call_steal_reply(h->pending) : NULL;
    const char *cookie = NULL;
    if (r && dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_METHOD_RETURN &&
        dbus_message_get_args(r, NULL, DBUS_TYPE_STRING, &cookie, DBUS_TYPE_INVALID)) {
        DBusMessage *m = dbus_message_new_method_call(DEST, PATH, IFACE, "clearSysState");
        dbus_message_append_args(m, DBUS_TYPE_STRING, &cookie, DBUS_TYPE_INVALID);
        dbus_connection_send(h->conn, m, NULL);
        dbus_message_unref(m);
        dbus_connection_flush(h->conn);
    } else if (r && dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_ERROR) {
        syslog(LOG_WARNING, "power: requestSysState failed: %s", dbus_message_get_error_name(r));
    }
    if (r)
        dbus_message_unref(r);
    if (h->pending) {
        dbus_pending_call_cancel(h->pending);
        dbus_pending_call_unref(h->pending);
    }
    dbus_connection_close(h->conn);
    dbus_connection_unref(h->conn);
    syslog(LOG_NOTICE, "power: phone may sleep again");
    free(h);
}
