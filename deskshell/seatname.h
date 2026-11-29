#ifndef DESKSHELL_SEATNAME_H
#define DESKSHELL_SEATNAME_H
#ifdef __cplusplus
extern "C" {
#endif
#include <stdint.h>
struct wl_display;
struct wl_client;
/* Send wl_seat.name to every client that binds a seat (Qt 6 needs it). */
void deskshell_name_seats(struct wl_display *display);
/* Has the client made an object of this interface (e.g. "wl_data_device")? */
int deskshell_client_has(struct wl_client *client, const char *iface);
/* wl_keyboard.modifiers (xkb masks) to every keyboard the client has. */
void deskshell_send_modifiers(struct wl_client *client, uint32_t depressed, uint32_t latched,
                              uint32_t locked, uint32_t group);
#ifdef __cplusplus
}
#endif
#endif
