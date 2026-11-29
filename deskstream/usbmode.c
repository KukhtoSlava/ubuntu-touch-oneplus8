/*
 * USB mode for the phone's Settings (USB page): read and change the
 * usb-moded mode over the system bus. Only the modes the page offers are
 * accepted, each optionally with ADB:
 *   charging_only  charging only
 *   mtp            file transfer
 *   desktop        network for "Desktop on PC" (NCM, see
 *                  /etc/usb-moded/dyn-modes/desktop.ini)
 *   rndis          sharing the phone's internet (USB tethering)
 * The choice is applied now (set_mode) and kept for the next cable
 * (set_config).
 */
#define _GNU_SOURCE
#include "usbmode.h"

#include <dbus/dbus.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>

#define SERVICE "com.meego.usb_moded"
#define PATH "/com/meego/usb_moded"
#define IFACE "com.meego.usb_moded"

static const char *const modes[] = { "charging_only", "mtp", "desktop", "rndis" };

static DBusConnection *bus(void)
{
    static DBusConnection *conn;
    if (!conn || !dbus_connection_get_is_connected(conn)) {
        DBusError err;
        dbus_error_init(&err);
        conn = dbus_bus_get(DBUS_BUS_SYSTEM, &err);
        if (!conn) {
            syslog(LOG_ERR, "usb: system bus: %s", err.message);
            dbus_error_free(&err);
            return NULL;
        }
        dbus_connection_set_exit_on_disconnect(conn, FALSE);
    }
    return conn;
}

/* Call method(arg) and copy its string reply. */
static int call(const char *method, const char *arg, char *out, size_t n)
{
    DBusConnection *c = bus();
    if (!c)
        return -1;
    DBusMessage *m = dbus_message_new_method_call(SERVICE, PATH, IFACE, method);
    if (arg)
        dbus_message_append_args(m, DBUS_TYPE_STRING, &arg, DBUS_TYPE_INVALID);
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *r = dbus_connection_send_with_reply_and_block(c, m, 3000, &err);
    dbus_message_unref(m);
    if (!r) {
        syslog(LOG_ERR, "usb: %s: %s", method, err.message);
        dbus_error_free(&err);
        return -1;
    }
    const char *s = "";
    int ok = dbus_message_get_args(r, &err, DBUS_TYPE_STRING, &s, DBUS_TYPE_INVALID);
    if (ok && out)
        snprintf(out, n, "%s", s);
    dbus_message_unref(r);
    dbus_error_free(&err);
    return ok ? 0 : -1;
}

int usbmode_get(char *current, size_t n_current, char *saved, size_t n_saved)
{
    int a = call("mode_request", NULL, current, n_current);
    int b = call("get_config", NULL, saved, n_saved);
    return a == 0 && b == 0 ? 0 : -1;
}

int usbmode_set(const char *mode)
{
    char base[32];
    snprintf(base, sizeof(base), "%s", mode);
    size_t len = strlen(base);
    if (len > 4 && !strcmp(base + len - 4, "_adb"))
        base[len - 4] = 0;
    int known = 0;
    for (unsigned i = 0; i < sizeof(modes) / sizeof(*modes); i++)
        known |= !strcmp(base, modes[i]);
    if (!known)
        return -1;
    char reply[64];
    if (call("set_config", mode, reply, sizeof(reply)) < 0 ||
        call("set_mode", mode, reply, sizeof(reply)) < 0)
        return -1;
    syslog(LOG_NOTICE, "USB mode set to %s", mode);
    return 0;
}
