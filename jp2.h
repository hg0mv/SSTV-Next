/* jp2.h - JPEG 2000 loading and saving via the system OpenJPEG library (optional, run time) */
#ifndef JP2_H
#define JP2_H
#include "image.h"
int    jp2_available(void);
image *jp2_load(const char *path);     /* NULL if not JPEG 2000 or no library */
/* codestream in memory; partial: it may be cut short, what is there is shown */
image *jp2_load_mem(const unsigned char *data, int len, int partial);
/* codestream (.j2k) of the best quality within max_bytes, malloc'd; NULL if it does not
   fit or without the library */
unsigned char *jp2_encode(const image *img, int max_bytes, int *len);
#endif
