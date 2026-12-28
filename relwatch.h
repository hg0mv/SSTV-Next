/* relwatch.h - tells when a newer stable release is out on GitHub
 *
 * One request to the "latest release" of the project (which leaves pre-releases out).
 * Nothing is downloaded and nothing is installed: the program only shows the version.
 */
#ifndef RELWATCH_H
#define RELWATCH_H

#include <stddef.h>

#define RELWATCH_PAGE "https://github.com/hg0mv/SSTV-Next/releases/latest"

int  ver_newer(const char *latest, const char *current);    /* 1 when latest is newer */
int  rel_tag(const char *json, char *tag, size_t n);        /* "tag_name" without the v; 0 ok */
void relwatch_start(void);                                  /* asks once, in a thread */
int  relwatch_poll(char *ver, size_t n);                    /* 1 once, when done; ver "" = no answer */

#endif
