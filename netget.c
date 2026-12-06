/* netget.c - a plain HTTP(S) GET (see netget.h) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#else
#include <dlfcn.h>
#endif
#include "netget.h"

typedef struct { char *b; size_t n, max; } buf;

#ifdef _WIN32
static int download(const char *url, buf *b)
{
    wchar_t wurl[600];
    if (!MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 600)) return -1;
    URL_COMPONENTS uc; memset(&uc, 0, sizeof uc); uc.dwStructSize = sizeof uc;
    wchar_t host[200], path[600], extra[400];
    uc.lpszHostName = host; uc.dwHostNameLength = 200;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 600;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 400;           /* the ?query part */
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) return -1;
    if (uc.dwExtraInfoLength && wcslen(path) + wcslen(extra) < 600) wcscat(path, extra);
    int rc = -1;
    HINTERNET s = WinHttpOpen(L"SSTV-Next", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return -1;
    WinHttpSetTimeouts(s, 15000, 15000, 15000, 15000);
    HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : NULL;
    if (r && WinHttpSendRequest(r, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, NULL)) {
        DWORD code = 0, sz = sizeof code;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX);
        if (code == 200) {
            rc = 0;
            for (;;) {
                DWORD got = 0;
                if (b->n >= b->max) { rc = -1; break; }
                if (!WinHttpReadData(r, b->b + b->n, (DWORD)(b->max - b->n), &got)) { rc = -1; break; }
                if (!got) break;
                b->n += got;
            }
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return rc;
}
#else
static size_t on_data(char *d, size_t sz, size_t nm, void *u)
{
    buf *b = u; size_t k = sz * nm;
    if (b->n + k > b->max) return 0;                    /* too big: stop */
    memcpy(b->b + b->n, d, k); b->n += k;
    return k;
}
static int download(const char *url, buf *b)
{
    static void *lib;
    if (!lib) lib = dlopen("libcurl.so.4", RTLD_NOW);
    if (!lib) lib = dlopen("libcurl-gnutls.so.4", RTLD_NOW);
    if (!lib) lib = dlopen("libcurl.so", RTLD_NOW);
    if (!lib) return -1;
    void *(*init)(void) = (void *(*)(void))dlsym(lib, "curl_easy_init");
    int (*setopt)(void *, int, ...) = (int (*)(void *, int, ...))dlsym(lib, "curl_easy_setopt");
    int (*perform)(void *) = (int (*)(void *))dlsym(lib, "curl_easy_perform");
    void (*cleanup)(void *) = (void (*)(void *))dlsym(lib, "curl_easy_cleanup");
    if (!init || !setopt || !perform || !cleanup) return -1;
    void *h = init();
    if (!h) return -1;
    setopt(h, 10002, url);                              /* CURLOPT_URL */
    setopt(h, 20011, on_data);                          /* CURLOPT_WRITEFUNCTION */
    setopt(h, 10001, (void *)b);                        /* CURLOPT_WRITEDATA */
    setopt(h, 52, 1L);                                  /* CURLOPT_FOLLOWLOCATION */
    setopt(h, 45, 1L);                                  /* CURLOPT_FAILONERROR */
    setopt(h, 13, 20L);                                 /* CURLOPT_TIMEOUT */
    setopt(h, 99, 1L);                                  /* CURLOPT_NOSIGNAL (threads) */
    setopt(h, 10018, "SSTV-Next");                      /* CURLOPT_USERAGENT */
    int rc = perform(h);
    cleanup(h);
    return rc == 0 ? 0 : -1;
}
#endif

char *net_get(const char *url, size_t max, size_t *len)
{
    if (len) *len = 0;
    if (!url || !*url) return NULL;
    buf b = { malloc(max + 1), 0, max };
    if (!b.b) return NULL;
    if (download(url, &b) != 0) { free(b.b); return NULL; }
    b.b[b.n] = 0;
    if (len) *len = b.n;
    return b.b;
}
