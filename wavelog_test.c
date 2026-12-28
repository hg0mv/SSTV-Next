/* wavelog_test.c - unit tests of the Wavelog upload (no network: the sender is faked) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <unistd.h>
#include "wavelog.h"

static char last_url[600], last_body[4000];
static long answer(long code, const char *text, const char *url, const char *json, char **reply, size_t *len)
{
    snprintf(last_url, sizeof last_url, "%s", url);
    snprintf(last_body, sizeof last_body, "%s", json ? json : "");
    *reply = code ? strdup(text) : NULL;
    if (len) *len = code ? strlen(text) : 0;
    return code;
}
#define SENDER(name, code, text) static long name(const char *u, const char *j, size_t m, char **r, size_t *l) \
    { (void)m; return answer(code, text, u, j, r, l); }
SENDER(send_404, 404, "not found")
SENDER(send_201, 201, "{\"status\":\"created\",\"adif_count\":1}")
SENDER(send_abort, 400, "{\"status\":\"abort\",\"messages\":[\"\",\"Wrong band\"]}")
SENDER(send_none, 0, "")
SENDER(send_301, 301, "")

static const char *info_text, *auth_text; static long info_code;
static long send_check(const char *u, const char *j, size_t m, char **r, size_t *l)
{
    (void)m;
    return strstr(u, "station_info") ? answer(info_code, info_text, u, j, r, l) : answer(200, auth_text, u, j, r, l);
}

/* the settings are corrected while the old ones are still being sent */
static volatile int sends;
static long send_fixing(const char *u, const char *j, size_t m, char **r, size_t *l)
{
    (void)m;
    if (++sends == 1) { wl_cfg good = { "good.org", "k", "1" }; wl_config(&good, 1); return answer(404, "no", u, j, r, l); }
    return answer(201, "{\"status\":\"created\"}", u, j, r, l);
}

static void write_file(const char *p, const char *s) { FILE *f = fopen(p, "w"); assert(f); fputs(s, f); fclose(f); }

int main(void)
{
    char u[600], b[4000], t[200]; int pend = 0;
    wl_endpoint("log.example.org/", "api/qso", u, sizeof u);
    assert(!strcmp(u, "https://log.example.org/index.php/api/qso"));
    wl_endpoint("http://10.0.0.2/wl/index.php", "api/qso", u, sizeof u);
    assert(!strcmp(u, "http://10.0.0.2/wl/index.php/api/qso"));

    wl_cfg c = { "x.org", "k\"ey", "3" };
    assert(wl_body(&c, "<COMMENT:3>a\\\"<EOR>", b, sizeof b) == 0);
    assert(strstr(b, "\"key\":\"k\\\"ey\"") && strstr(b, "a\\\\\\\"<EOR>"));
    assert(strstr(b, "\"station_profile_id\":\"3\"") && strstr(b, "\"type\":\"adif\""));
    assert(wl_body(&c, "<EOR>", b, 20) == -1);

    assert(wl_result(201, "{\"status\":\"created\"}") == WL_OK);
    assert(wl_result(200, "<html>") == WL_CONFIG && wl_result(404, "") == WL_CONFIG);
    assert(wl_result(401, "") == WL_CONFIG && wl_result(302, "") == WL_CONFIG);
    assert(wl_result(400, "{\"status\":\"abort\"}") == WL_REJECTED);
    assert(wl_result(0, NULL) == WL_RETRY && wl_result(429, "") == WL_RETRY && wl_result(503, "") == WL_RETRY);

    char dir[] = "/tmp/wltest.XXXXXX"; assert(mkdtemp(dir));
    char q[300], rej[320]; snprintf(q, sizeof q, "%s/wavelog.queue", dir); snprintf(rej, sizeof rej, "%s.rejected", q);

    /* a failure keeps the queue, also over a restart */
    wl_init(q); wl_config(&c, 1); wl_queue("<CALL:4>AA1A<EOR>"); wl_queue("<CALL:4>BB2B<EOR>");
    assert(wl_step(send_404) == WL_CONFIG); assert(wl_status(t, sizeof t, &pend) == -1 && pend == 2);
    wl_init(q); wl_config(&c, 1); wl_status(t, sizeof t, &pend); assert(pend == 2);
    assert(wl_step(send_none) == WL_RETRY); assert(wl_status(t, sizeof t, &pend) == 2 && pend == 2);
    /* a rejected record is set aside and does not block the next one */
    assert(wl_step(send_abort) == WL_REJECTED); wl_status(t, sizeof t, &pend); assert(strstr(t, "Wrong band") && pend == 1);
    FILE *f = fopen(rej, "r"); assert(f && fgets(b, sizeof b, f) && strstr(b, "AA1A")); fclose(f);
    assert(wl_step(send_201) == WL_OK); assert(strstr(last_body, "BB2B"));
    assert(!strcmp(last_url, "https://x.org/index.php/api/qso"));
    assert(wl_status(t, sizeof t, &pend) == 0 && pend == 0 && !strstr(t, "k\"ey"));
    assert(wl_step(send_201) == WL_IDLE);

    /* a half-written line is left out */
    write_file(q, "<CALL:4>CC3C\n<CALL:4>DD4D<EOR>\n"); wl_init(q); wl_config(&c, 1);
    wl_status(t, sizeof t, &pend); assert(pend == 1);
    /* switched off: nothing new is queued, nothing is sent */
    wl_config(&c, 0); wl_queue("<CALL:4>EE5E<EOR>"); wl_status(t, sizeof t, &pend); assert(pend == 1);
    assert(wl_step(send_201) == WL_IDLE);

    /* the Test button */
    wl_cfg k = { "x.org", "abc", "3" }; wl_init(q); wl_config(&k, 1);
    info_code = 200; auth_text = "<auth><status>Valid</status><rights>rw</rights></auth>";
    info_text = "[{\"station_id\":\"1\",\"station_profile_name\":\"Home\",\"station_callsign\":\"N0AAA\"},"
                "{\"station_id\":\"3\",\"station_profile_name\":\"Portable\",\"station_callsign\":\"N0BBB\"}]";
    assert(wl_check(send_check, t, sizeof t) == 0 && !strcmp(t, "OK: N0BBB / Portable"));
    auth_text = "<auth><status>Valid</status><rights>r</rights></auth>";
    assert(wl_check(send_check, t, sizeof t) == -1 && strstr(t, "read only"));
    info_text = "[]";
    assert(wl_check(send_check, t, sizeof t) == -1 && strstr(t, "station profile 3 not found"));
    info_code = 401; info_text = "{\"status\":\"failed\"}";
    assert(wl_check(send_check, t, sizeof t) == -1 && strstr(t, "wrong API key") && !strstr(t, "abc"));

    /* a redirect (http to https): said so, by Test and by the upload */
    info_code = 301; info_text = "";
    assert(wl_check(send_check, t, sizeof t) == -1 && strstr(t, "redirects") && strstr(t, "https://"));
    remove(q); wl_init(q); wl_config(&k, 1); wl_queue("<CALL:4>GG7G<EOR>");
    assert(wl_step(send_301) == WL_CONFIG); wl_status(t, sizeof t, &pend); assert(strstr(t, "redirects") && pend == 1);

    /* switched on with something missing: an error, not a silent queue */
    wl_cfg half = { "x.org", "abc", "" }; remove(q); wl_init(q); wl_config(&half, 1);
    assert(wl_status(t, sizeof t, &pend) == -1 && strstr(t, "station ID"));
    wl_queue("<CALL:4>HH8H<EOR>"); assert(wl_status(t, sizeof t, &pend) == -1 && strstr(t, "station ID") && pend == 1);

    wl_cfg bad = { "bad.org", "k", "1" };
    remove(q); wl_init(q); wl_start_with(send_fixing); wl_config(&bad, 1); wl_queue("<CALL:4>FF6F<EOR>");
    for (int i = 0; i < 200; i++) { wl_status(t, sizeof t, &pend); if (!pend) break; usleep(10000); }
    assert(pend == 0 && sends == 2);

    remove(q); remove(rej); rmdir(dir);
    puts("wavelog_test: ok");
    return 0;
}
