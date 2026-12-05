/* camera.h - webcam pictures for transmission
 *
 * Linux: V4L2 (/dev/video*), YUYV or MJPEG. Windows: Media Foundation, loaded at run time
 * (so the program still starts on Windows "N" editions without it). No other libraries.
 * The camera runs in its own thread; the newest frame is fetched with cam_frame().
 */
#ifndef CAMERA_H
#define CAMERA_H

#include <stddef.h>
#include "image.h"

enum { CAM_OFF = 0, CAM_STARTING, CAM_LIVE, CAM_ERROR };

/* open camera number idx (counted among the cameras found, wraps round); returns at once */
void cam_start(int idx);
void cam_stop(void);
/* the state; name: the camera's name (CAM_LIVE) or the reason (CAM_ERROR);
   idx/count: which camera of how many (may be NULL) */
int  cam_state(char *name, size_t n, int *idx, int *count);
/* a copy of the newest frame if it is newer than *gen (then *gen is updated), else NULL */
image *cam_frame(unsigned *gen);

#endif
