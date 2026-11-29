/* usb-moded mode for the phone's USB settings page. */
#ifndef DESKSTREAM_USBMODE_H
#define DESKSTREAM_USBMODE_H

#include <stddef.h>

/* Mode in use now (e.g. "mtp", "undefined" without a cable) and the one
 * chosen for the next connection. */
int usbmode_get(char *current, size_t n_current, char *saved, size_t n_saved);
/* charging_only, mtp, desktop or rndis, optionally with "_adb". */
int usbmode_set(const char *mode);

#endif
