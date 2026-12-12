/* ftp.h - uploads received pictures to an FTP server in the background
 *
 * Plain FTP or FTPS (FTP over TLS: explicit with AUTH TLS, or implicit on port 990;
 * the data connections are encrypted too, PROT P), passive mode (EPSV, then PASV), binary. Every queued file is uploaded
 * under its own name into the given folder (created when missing); with 'latest'
 * it is also stored as latest.png (through a temporary name, so a web page never
 * shows a half-written file). Failed uploads stay queued and are tried again later.
 */
#ifndef FTP_H
#define FTP_H

#include <stddef.h>

typedef struct {
    char host[128];
    int  port;              /* 21 */
    char user[64];
    char pass[64];
    char dir[200];          /* folder on the server, e.g. /public_html/sstv ("" = login folder) */
    int  latest;            /* also store the newest picture as latest.png */
    int  tls;               /* 0 plain FTP, 1 FTPS (AUTH TLS, explicit), 2 implicit FTPS */
    int  verify;            /* FTPS: check the server's certificate (and its name) */
} ftp_cfg;

void ftp_start(void);                       /* the background thread */
void ftp_stop(void);
void ftp_config(const ftp_cfg *c, int on);  /* takes effect for the next upload */
void ftp_queue(const char *path);           /* ignored when uploading is off */
void ftp_test(void);                        /* log in and check the folder, result in the status */
/* last result for the UI: returns 0 ok / idle, 1 working, 2 warning, -1 error; the text says what happened */
int  ftp_status(char *text, size_t n, int *pending);

#endif
