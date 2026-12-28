/* netget.h - a plain HTTP(S) GET for the background downloads (contest list, spots)
 *
 * Linux: libcurl, loaded at run time (no build dependency; without it nothing is fetched).
 * Windows: WinHTTP. A GET carries only the user agent "SSTV-Next".
 */
#ifndef NETGET_H
#define NETGET_H

#include <stddef.h>

/* the body of url (status 200 only), 0-terminated, at most max bytes; NULL on any error.
   *len gets its length. The caller frees it. Blocks (timeouts ~20 s): call from a thread. */
char *net_get(const char *url, size_t max, size_t *len);

/* json == NULL: GET. Otherwise a POST of json (Content-Type and Accept: application/json).
   Redirects are not followed (net_get does follow them). Returns the HTTP status, or 0
   when no answer came (or it was longer than max). *reply gets the body for any status,
   0-terminated, the caller frees it; NULL when 0 is returned. Blocks: call from a thread. */
long net_request(const char *url, const char *json, size_t max, char **reply, size_t *len);

#endif
