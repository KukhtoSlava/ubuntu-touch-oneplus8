/* Trusting browsers: a request is confirmed on the phone, then the browser
 * keeps a device token (cookie). */
#ifndef DESKSTREAM_PAIRING_H
#define DESKSTREAM_PAIRING_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

struct pairing;

/* Called when a request changes state (asked on the phone, decided...). */
typedef void (*pairing_changed_cb)(void *ctx);

struct pairing *pairing_new(const char *state_dir, uid_t uid, gid_t gid,
                            pairing_changed_cb cb, void *ctx);
/* fd to watch for EPOLLIN (answers from the phone's notification). */
int pairing_fd(struct pairing *p);
void pairing_dispatch(struct pairing *p);

enum pairing_state { PAIR_WAITING, PAIR_ALLOWED, PAIR_DENIED, PAIR_UNKNOWN };

/* A browser asks to be trusted. Fills a request id (hex) and the short code
 * shown on both screens. Returns -1 (with retry_after) while another
 * request is open or after a recent refusal. */
int pairing_request(struct pairing *p, const char *name, const char *ip,
                    char id[17], char code[5], int *retry_after);
/* Poll a request; on PAIR_ALLOWED token gets the new device token, once. */
enum pairing_state pairing_poll(struct pairing *p, const char *id,
                                char token[65]);
/* Decision from the phone's UI. */
int pairing_decide(struct pairing *p, const char *id, int allow);

/* Known device? Updates its last-seen time; name may be NULL. */
int pairing_device_valid(struct pairing *p, const char *token, const char *ip,
                         char *name, size_t name_len);
int pairing_forget(struct pairing *p, const char *device_id);

/* JSON fragments for the phone UI: "devices":[...],"pending":{...}|null */
size_t pairing_json(struct pairing *p, char *out, size_t n);

/* JSON string escaping helper (shared with the status output). */
size_t json_escape(char *out, size_t n, const char *s);

#endif
