/* netget_test.c - unit test of net_request against a tiny local server (Linux; skipped without libcurl) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "netget.h"

static const char *answers[] = {
    "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nhi",
    "HTTP/1.1 401 Unauthorized\r\nContent-Length: 19\r\nConnection: close\r\n\r\n{\"status\":\"failed\"}",
    "HTTP/1.1 302 Found\r\nLocation: /other\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
    "HTTP/1.1 404 Not Found\r\nContent-Length: 2\r\nConnection: close\r\n\r\nno",
    "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\n12345",
    "HTTP/1.1 301 Moved\r\nLocation: /other\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
    "HTTP/1.1 302 Found\r\nLocation: /other\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
    "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\nmoved",
};
#define NA (int)(sizeof answers / sizeof *answers)
static char seen[NA][4000];
static int lfd;

static void *server(void *u)
{
    (void)u;
    for (int i = 0; i < NA; i++) {
        int s = accept(lfd, NULL, NULL); if (s < 0) break;
        size_t n = 0;
        for (;;) {                                  /* the headers, then the body they announce */
            ssize_t k = recv(s, seen[i] + n, sizeof seen[i] - 1 - n, 0); if (k <= 0) break;
            n += (size_t)k; seen[i][n] = 0;
            char *e = strstr(seen[i], "\r\n\r\n"); if (!e) continue;
            char *cl = strstr(seen[i], "Content-Length: ");
            if (!cl || strlen(e + 4) >= (size_t)atoi(cl + 16)) break;
        }
        send(s, answers[i], strlen(answers[i]), 0);
        close(s);
    }
    return NULL;
}

int main(void)
{
    if (!dlopen("libcurl.so.4", RTLD_NOW) && !dlopen("libcurl-gnutls.so.4", RTLD_NOW) && !dlopen("libcurl.so", RTLD_NOW)) {
        puts("netget_test: skipped (no libcurl)"); return 0;
    }
    lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(lfd, (struct sockaddr *)&a, sizeof a) == 0 && listen(lfd, 8) == 0);
    socklen_t al = sizeof a; getsockname(lfd, (struct sockaddr *)&a, &al);
    char url[64]; snprintf(url, sizeof url, "http://127.0.0.1:%d/x", ntohs(a.sin_port));
    unsetenv("http_proxy"); setenv("no_proxy", "127.0.0.1", 1);
    pthread_t th; pthread_create(&th, NULL, server, NULL);

    char *r; size_t n;
    assert(net_request(url, NULL, 1000, &r, &n) == 200 && !strcmp(r, "hi") && n == 2); free(r);
    assert(net_request(url, "{\"a\":1}", 1000, &r, &n) == 401 && strstr(r, "failed")); free(r);
    assert(!strncmp(seen[1], "POST ", 5) && strstr(seen[1], "Content-Type: application/json") && strstr(seen[1], "{\"a\":1}"));
    assert(net_request(url, "{}", 1000, &r, &n) == 302); free(r);          /* a POST does not follow it */
    assert(net_get(url, 1000, &n) == NULL && n == 0);                      /* 404 */
    assert(net_request(url, NULL, 3, &r, &n) == 0 && r == NULL);           /* longer than max */
    assert(net_request(url, NULL, 1000, &r, &n) == 301); free(r);          /* nor a GET: Test must see what an upload sees */
    r = net_get(url, 1000, &n); assert(r && !strcmp(r, "moved")); free(r); /* the downloads do follow */
    assert(net_request("http://127.0.0.1:1/", NULL, 1000, &r, &n) == 0 && r == NULL);
    pthread_join(th, NULL);
    puts("netget_test: ok");
    return 0;
}
