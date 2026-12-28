/* relwatch.c - tells when a newer stable release is out (see relwatch.h) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <pthread.h>
#include "relwatch.h"
#include "netget.h"

#define API "https://api.github.com/repos/hg0mv/SSTV-Next/releases/latest"

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static int done;
static char found[32];

/* "v1.2.3-test1" -> 1, 2, 3 and pre = 1; -1 when it is no version */
static int parse(const char *s, long v[3], int *pre)
{
    if (*s == 'v') s++;
    v[0] = v[1] = v[2] = 0;
    for (int i = 0; i < 3; i++) {
        if (!isdigit((unsigned char)*s)) return -1;
        char *e; v[i] = strtol(s, &e, 10); s = e;
        if (*s != '.') break;
        s++;
    }
    if (*s && *s != '-') return -1;
    *pre = *s == '-';
    return 0;
}

int ver_newer(const char *latest, const char *current)
{
    long a[3], b[3]; int pa, pb;
    if (parse(latest, a, &pa) || parse(current, b, &pb) || pa) return 0;
    for (int i = 0; i < 3; i++) if (a[i] != b[i]) return a[i] > b[i];
    return pb;                              /* 1.1.2 is newer than 1.1.2-test2 */
}

int rel_tag(const char *json, char *tag, size_t n)
{
    const char *p = strstr(json, "\"tag_name\"");
    if (!p) return -1;
    p += 10;
    while (*p == ' ' || *p == ':') p++;
    if (*p++ != '"') return -1;
    if (*p == 'v') p++;
    size_t o = 0;
    for (; *p && *p != '"'; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '.' || *p == '-') || o + 1 >= n) return -1;
        tag[o++] = *p;
    }
    if (*p != '"' || !o) return -1;
    tag[o] = 0;
    return 0;
}

static void *worker(void *unused)
{
    (void)unused;
    char tag[32] = "";
    char *j = net_get(API, 256 * 1024, NULL);
    if (j && rel_tag(j, tag, sizeof tag) != 0) tag[0] = 0;
    free(j);
    pthread_mutex_lock(&mx);
    snprintf(found, sizeof found, "%s", tag); done = 1;
    pthread_mutex_unlock(&mx);
    return NULL;
}

void relwatch_start(void)
{
    pthread_t t;
    if (pthread_create(&t, NULL, worker, NULL) == 0) pthread_detach(t);
}

int relwatch_poll(char *ver, size_t n)
{
    pthread_mutex_lock(&mx);
    int r = done;
    if (r) { snprintf(ver, n, "%s", found); done = 0; }
    pthread_mutex_unlock(&mx);
    return r;
}
