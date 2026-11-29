#ifndef DESKSTREAM_POWER_H
#define DESKSTREAM_POWER_H

/* Keep the phone awake while somebody watches the desktop: the screen of
 * the phone may go off and lock, but the system must not suspend under the
 * stream. Through repowerd (com.lomiri.Repowerd.requestSysState); the hold
 * belongs to a D-Bus connection of our own, so a crash releases it too. */
struct power_hold;

struct power_hold *power_hold(const char *name);
void power_release(struct power_hold *h);

#endif
