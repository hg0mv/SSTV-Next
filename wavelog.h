/* wavelog.h - uploads logged QSOs to a Wavelog server in the background
 *
 * Every QSO is first written to a queue file (one ADIF record per line) and leaves it
 * only when Wavelog answered "created", so nothing is lost without a network or over a
 * restart. A record the server rejects is moved to <queue>.rejected. The local ADIF log
 * is not touched, and only QSOs logged while uploading is on are sent.
 */
#ifndef WAVELOG_H
#define WAVELOG_H

#include <stddef.h>

typedef struct { char url[200], key[64], station[12]; } wl_cfg;

/* what an upload came to */
enum { WL_IDLE, WL_OK, WL_RETRY, WL_CONFIG, WL_REJECTED };

/* net_request(), or a fake in the tests */
typedef long (*wl_send_fn)(const char *url, const char *json, size_t max, char **reply, size_t *len);

void wl_endpoint(const char *url, const char *path, char *out, size_t n);
int  wl_body(const wl_cfg *c, const char *adif, char *out, size_t n);   /* 0 ok, -1 does not fit */
int  wl_result(long status, const char *reply);

void wl_init(const char *queue_path);       /* loads the queue; no thread */
void wl_start(void);                        /* the background thread */
void wl_start_with(wl_send_fn send);        /* the same with a fake sender, for the tests */
void wl_config(const wl_cfg *c, int on);
void wl_queue(const char *adif);            /* ignored when uploading is off */
int  wl_step(wl_send_fn send);              /* sends the oldest one, WL_* */
int  wl_check(wl_send_fn send, char *msg, size_t n);    /* key, station and write right: 0 ok, -1 not */
void wl_test(void);                         /* the thread runs wl_check, result in the status */
/* for the UI: returns 0 ok / idle, 1 working, 2 warning, -1 error; the text says what happened */
int  wl_status(char *text, size_t n, int *pending);

#endif
