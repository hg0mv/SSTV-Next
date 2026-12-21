/* nds_pic.c - a picture made small enough for NDS-500 */
#include <stdlib.h>
#include "imgio.h"
#include "jp2.h"
#include "nds.h"
#include "nds_pic.h"

unsigned char *nds_picture(const image *src, int w, int h, int max_bytes, int *len, int *type, int *ow, int *oh)
{
	double s = (double)w / src->w, sh = (double)h / src->h;
	if (sh < s) s = sh;
	if (s > 1) s = 1;
	/* JPEG has a lowest useful quality: if that is too long, the picture gets smaller */
	for (int i = 0; i < 8; i++, s *= 0.8) {
		int pw = (int)(src->w * s + 0.5), ph = (int)(src->h * s + 0.5), q;
		image *p = img_fit(src, pw < 1 ? 1 : pw, ph < 1 ? 1 : ph);
		if (!p) return NULL;
		*ow = p->w; *oh = p->h;
		*type = NDS_T_J2K;
		unsigned char *b = i ? NULL : jp2_encode(p, max_bytes, len);
		if (!b) {
			*type = NDS_T_JPEG;
			b = img_jpeg_fit(p, max_bytes, len, &q);
			if (b && (*len > max_bytes || (q < 15 && i < 4))) { free(b); b = NULL; }
		}
		image_free(p);
		if (b) return b;
	}
	return NULL;
}
