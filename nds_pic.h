/* nds_pic.h - a picture made small enough for NDS-500 */
#ifndef NDS_PIC_H
#define NDS_PIC_H
#include "image.h"
/* the picture within w x h (aspect kept, never enlarged) and max_bytes: JPEG 2000, or JPEG
   without the OpenJPEG library; malloc'd file, *type = NDS_T_...; NULL if impossible */
unsigned char *nds_picture(const image *src, int w, int h, int max_bytes, int *len, int *type, int *ow, int *oh);
#endif
