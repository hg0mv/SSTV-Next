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
static long download(const char *url, const char *json, int follow, buf *b)
{
    wchar_t wurl[600];
    if (!MultiByteToWideChar(CP_UTF8, 0, url, -1, wurl, 600)) return 0;
    URL_COMPONENTS uc; memset(&uc, 0, sizeof uc); uc.dwStructSize = sizeof uc;
    wchar_t host[200], path[600], extra[400];
    uc.lpszHostName = host; uc.dwHostNameLength = 200;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 600;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 400;           /* the ?query part */
    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) return 0;
    if (uc.dwExtraInfoLength && wcslen(path) + wcslen(extra) < 600) wcscat(path, extra);
    long rc = 0;
    HINTERNET s = WinHttpOpen(L"SSTV-Next", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return 0;
    WinHttpSetTimeouts(s, 15000, 15000, 15000, 15000);
    HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, json ? L"POST" : L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : NULL;
    if (r && !follow) {
        DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(r, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof never);
    }
    DWORD jl = json ? (DWORD)strlen(json) : 0;
    if (r && WinHttpSendRequest(r, json ? L"Content-Type: application/json\r\nAccept: application/json\r\n" : WINHTTP_NO_ADDITIONAL_HEADERS,
                                json ? (DWORD)-1 : 0, json ? (LPVOID)json : WINHTTP_NO_REQUEST_DATA, jl, jl, 0)
        && WinHttpReceiveResponse(r, NULL)) {
        DWORD code = 0, sz = sizeof code;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX);
        rc = (long)code;
        for (;;) {
            DWORD got = 0, avail = 0;
            if (!WinHttpQueryDataAvailable(r, &avail)) { rc = 0; break; }
            if (!avail) break;
            if (avail > b->max - b->n) { rc = 0; break; }              /* too big */
            if (!WinHttpReadData(r, b->b + b->n, avail, &got)) { rc = 0; break; }
            if (!got) break;
            b->n += got;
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
static long download(const char *url, const char *json, int follow, buf *b)
{
    static void *lib;
    void *l = __atomic_load_n(&lib, __ATOMIC_ACQUIRE);          /* several threads come here */
    if (!l) l = dlopen("libcurl.so.4", RTLD_NOW);
    if (!l) l = dlopen("libcurl-gnutls.so.4", RTLD_NOW);
    if (!l) l = dlopen("libcurl.so", RTLD_NOW);
    if (!l) return 0;
    __atomic_store_n(&lib, l, __ATOMIC_RELEASE);
    void *(*init)(void) = (void *(*)(void))dlsym(l, "curl_easy_init");
    int (*setopt)(void *, int, ...) = (int (*)(void *, int, ...))dlsym(l, "curl_easy_setopt");
    int (*perform)(void *) = (int (*)(void *))dlsym(l, "curl_easy_perform");
    int (*getinfo)(void *, int, ...) = (int (*)(void *, int, ...))dlsym(l, "curl_easy_getinfo");
    void (*cleanup)(void *) = (void (*)(void *))dlsym(l, "curl_easy_cleanup");
    void *(*append)(void *, const char *) = (void *(*)(void *, const char *))dlsym(l, "curl_slist_append");
    void (*free_all)(void *) = (void (*)(void *))dlsym(l, "curl_slist_free_all");
    if (!init || !setopt || !perform || !getinfo || !cleanup || !append || !free_all) return 0;
    void *h = init(), *hdr = NULL;
    if (!h) return 0;
    setopt(h, 10002, url);                              /* CURLOPT_URL */
    setopt(h, 20011, on_data);                          /* CURLOPT_WRITEFUNCTION */
    setopt(h, 10001, (void *)b);                        /* CURLOPT_WRITEDATA */
    if (json) {
        hdr = append(NULL, "Content-Type: application/json");
        hdr = append(hdr, "Accept: application/json");
        hdr = append(hdr, "Expect:");                   /* send the body at once */
        setopt(h, 10023, hdr);                          /* CURLOPT_HTTPHEADER */
        setopt(h, 10015, json);                         /* CURLOPT_POSTFIELDS */
    }
    if (follow) setopt(h, 52, 1L);                      /* CURLOPT_FOLLOWLOCATION */
    setopt(h, 13, 20L);                                 /* CURLOPT_TIMEOUT */
    setopt(h, 99, 1L);                                  /* CURLOPT_NOSIGNAL (threads) */
    setopt(h, 10018, "SSTV-Next");                      /* CURLOPT_USERAGENT */
    long code = 0;
    if (perform(h) != 0 || getinfo(h, 0x200002, &code) != 0) code = 0;   /* CURLINFO_RESPONSE_CODE */
    cleanup(h);
    if (hdr) free_all(hdr);
    return code;
}
#endif

static long request(const char *url, const char *json, int follow, size_t max, char **reply, size_t *len)
{
    *reply = NULL;
    if (len) *len = 0;
    if (!url || !*url) return 0;
    buf b = { malloc(max + 1), 0, max };
    if (!b.b) return 0;
    long code = download(url, json, follow, &b);
    if (!code) { free(b.b); return 0; }
    b.b[b.n] = 0;
    *reply = b.b;
    if (len) *len = b.n;
    return code;
}

long net_request(const char *url, const char *json, size_t max, char **reply, size_t *len)
{
    return request(url, json, 0, max, reply, len);
}

char *net_get(const char *url, size_t max, size_t *len)
{
    char *r; size_t n;
    if (len) *len = 0;
    if (request(url, NULL, 1, max, &r, &n) != 200) { free(r); return NULL; }
    if (len) *len = n;
    return r;
}
