/* spotpost.h - sends one spot to a DX cluster node (telnet, login with the callsign)
 *
 * Used for the optional "Spot me" during a transmission: off by default, only after a click,
 * at most one per SPOTPOST_GAP seconds, never while a contest runs (self-spotting is not
 * allowed in contests and is frowned upon on many clusters).
 */
#ifndef SPOTPOST_H
#define SPOTPOST_H

#include <stddef.h>

#define SPOTPOST_DEFAULT_NODE "dxc.ve7cc.net:23"
#define SPOTPOST_GAP (30 * 60)

/* starts the sending in the background; 0 = started, -1 = one is still running */
int  spotpost_send(const char *node, const char *call, double khz, const char *dx, const char *comment);
/* the state: 0 idle, 1 sending, 2 sent, -1 failed; msg gets a line for the UI */
int  spotpost_state(char *msg, size_t n);

/* for tests: the whole dialogue on an open socket (fd), no thread */
int  spotpost_dialogue(int fd, const char *call, double khz, const char *dx, const char *comment, char *msg, size_t n);

#endif
