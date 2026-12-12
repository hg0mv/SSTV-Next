/* netget.h - a plain HTTP(S) GET for the background downloads (contest list, spots)
 *
 * Linux: libcurl, loaded at run time (no build dependency; without it nothing is fetched).
 * Windows: WinHTTP. The request carries only the user agent "SSTV-Next".
 */
#ifndef NETGET_H
#define NETGET_H

#include <stddef.h>

/* the body of url (status 200 only), 0-terminated, at most max bytes; NULL on any error.
   *len gets its length. The caller frees it. Blocks (timeouts ~20 s): call from a thread. */
char *net_get(const char *url, size_t max, size_t *len);

#endif
