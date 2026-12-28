/* relwatch_test.c - unit tests of the release watcher's version logic */
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include "relwatch.h"

int main(void)
{
    char t[32];
    assert(ver_newer("1.1.2", "1.1.1") && ver_newer("1.1.2", "1.1.2-test2"));
    assert(ver_newer("v1.2", "1.1.9") && ver_newer("1.10.0", "1.9.0"));
    assert(!ver_newer("1.1.2", "1.2-test2") && !ver_newer("1.1.2", "1.1.2") && !ver_newer("1.1", "1.1.0"));
    assert(!ver_newer("1.1.3-test1", "1.1.2") && !ver_newer("nds500-1.2", "1.0") && !ver_newer("", "1.0"));
    assert(rel_tag("{\"url\":\"x\",\"tag_name\": \"v1.1.2\"}", t, sizeof t) == 0 && !strcmp(t, "1.1.2"));
    assert(rel_tag("{\"message\":\"rate limit\"}", t, sizeof t) != 0);
    assert(rel_tag("{\"tag_name\":\"v1.2\\nwavelog_on=1\"}", t, sizeof t) != 0);  /* it goes into the config file */
    puts("relwatch_test: ok");
    return 0;
}
