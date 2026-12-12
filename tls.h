/* tls.h - a TLS client on an already connected socket, for FTPS (see ftp.c)
 *
 * Linux: OpenSSL (libssl). Windows: SChannel, the TLS of Windows itself, so the
 * Windows build needs no extra DLL and uses the certificates Windows trusts.
 * The socket stays the caller's: tls_close() ends TLS but does not close it.
 */
#ifndef TLS_H
#define TLS_H

#include <stddef.h>
#include <stdint.h>

typedef struct tls tls;

/* handshake on socket s (intptr_t: a SOCKET on Windows, an fd elsewhere).
   host: the server name, checked against its certificate when verify is set.
   reuse: an open TLS connection whose session this one continues (FTPS data
   connections: many servers insist on it), or NULL.
   NULL on failure, err says why. */
tls *tls_open(intptr_t s, const char *host, int verify, tls *reuse, char *err, size_t n);
int  tls_send(tls *t, const void *p, int n);    /* bytes sent, <= 0 error */
int  tls_recv(tls *t, void *p, int n);          /* bytes read, 0 closed, < 0 error / timeout */
void tls_close(tls *t);                         /* close_notify, then free */
const char *tls_version(tls *t);                /* "TLS 1.3" etc. */

#endif
