/* camera.c - webcam pictures for transmission (see camera.h)
 *
 * Linux: V4L2 with memory-mapped buffers, MJPEG (decoded by stb_image; webcams often leave
 * out the Huffman tables, the standard ones are put in) or YUYV.
 * Windows: Media Foundation source reader, which converts any camera format to RGB32.
 * The DLLs are loaded at run time: without them only the camera is missing.
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <linux/videodev2.h>
#include "imgio.h"
#endif
#include "camera.h"

#define FRAME_MS 125              /* at most 8 pictures a second go to the program */

static pthread_mutex_t cm = PTHREAD_MUTEX_INITIALIZER;
static pthread_t th;
static int th_up = 0, want_idx = 0;
static atomic_int run = 0;
static int st = CAM_OFF, st_idx = 0, st_count = 0;
static char st_name[200] = "";
static image *frame = NULL;
static unsigned frame_gen = 0;

static void set_state(int s, const char *name, int idx, int count)
{
    pthread_mutex_lock(&cm);
    st = s; st_idx = idx; st_count = count;
    snprintf(st_name, sizeof st_name, "%s", name ? name : "");
    pthread_mutex_unlock(&cm);
}

static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec * 1e-6; }

/* a new picture from the camera thread; the first one makes the camera live */
static void publish(image *im, const char *name, int idx, int count)
{
    if (!im) return;
    pthread_mutex_lock(&cm);
    image_free(frame); frame = im; frame_gen++;
    if (st != CAM_LIVE) { st = CAM_LIVE; st_idx = idx; st_count = count; snprintf(st_name, sizeof st_name, "%s", name); }
    pthread_mutex_unlock(&cm);
}

static int wrap(int i, int n) { return ((i % n) + n) % n; }

#ifndef _WIN32
/* ---- Linux: V4L2 ------------------------------------------------------------------- */

/* the standard JPEG Huffman tables (as in stb_image_write.h, JPEG spec annex K.3) */
static const unsigned char std_dc_luminance_nrcodes[] = {0,0,1,5,1,1,1,1,1,1,0,0,0,0,0,0,0};
static const unsigned char std_dc_luminance_values[] = {0,1,2,3,4,5,6,7,8,9,10,11};
static const unsigned char std_ac_luminance_nrcodes[] = {0,0,2,1,3,3,2,4,3,5,5,4,4,0,0,1,0x7d};
static const unsigned char std_ac_luminance_values[] = {
      0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,
      0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
      0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,
      0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,
      0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,
      0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
      0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa
};
static const unsigned char std_dc_chrominance_nrcodes[] = {0,0,3,1,1,1,1,1,1,1,1,1,0,0,0,0,0};
static const unsigned char std_dc_chrominance_values[] = {0,1,2,3,4,5,6,7,8,9,10,11};
static const unsigned char std_ac_chrominance_nrcodes[] = {0,0,2,1,2,4,4,3,4,7,5,4,4,0,1,2,0x77};
static const unsigned char std_ac_chrominance_values[] = {
      0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,
      0xa1,0xb1,0xc1,0x09,0x23,0x33,0x52,0xf0,0x15,0x62,0x72,0xd1,0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,
      0x27,0x28,0x29,0x2a,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,
      0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,
      0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,
      0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,
      0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa
};

static int dht_put(unsigned char *o, int cls, const unsigned char *nrcodes, const unsigned char *vals, int nv)
{
    o[0] = (unsigned char)cls;
    memcpy(o + 1, nrcodes + 1, 16);
    memcpy(o + 17, vals, (size_t)nv);
    return 17 + nv;
}

/* MJPEG frame without a DHT segment: put the standard tables in before the scan.
   Returns a malloc'd copy (*olen set), or NULL when the frame is fine as it is. */
static unsigned char *mjpeg_fix(const unsigned char *d, size_t len, size_t *olen)
{
    if (len < 4 || d[0] != 0xFF || d[1] != 0xD8) return NULL;
    size_t i = 2;
    while (i + 4 <= len) {
        if (d[i] != 0xFF) return NULL;
        unsigned m = d[i + 1];
        if (m == 0xFF) { i++; continue; }                       /* fill byte */
        if (m == 0xC4) return NULL;                             /* has its own tables */
        if (m == 0xDA) break;                                   /* start of scan */
        i += 2 + (size_t)((d[i + 2] << 8) | d[i + 3]);
    }
    if (i + 4 > len) return NULL;
    unsigned char seg[4 + 4 * 17 + 12 + 12 + 162 + 162];
    int n = 4;
    n += dht_put(seg + n, 0x00, std_dc_luminance_nrcodes, std_dc_luminance_values, (int)sizeof std_dc_luminance_values);
    n += dht_put(seg + n, 0x10, std_ac_luminance_nrcodes, std_ac_luminance_values, (int)sizeof std_ac_luminance_values);
    n += dht_put(seg + n, 0x01, std_dc_chrominance_nrcodes, std_dc_chrominance_values, (int)sizeof std_dc_chrominance_values);
    n += dht_put(seg + n, 0x11, std_ac_chrominance_nrcodes, std_ac_chrominance_values, (int)sizeof std_ac_chrominance_values);
    seg[0] = 0xFF; seg[1] = 0xC4; seg[2] = (unsigned char)((n - 2) >> 8); seg[3] = (unsigned char)((n - 2) & 255);
    unsigned char *o = malloc(len + (size_t)n);
    if (!o) return NULL;
    memcpy(o, d, i); memcpy(o + i, seg, (size_t)n); memcpy(o + i + n, d + i, len - i);
    *olen = len + (size_t)n;
    return o;
}

static image *from_mjpeg(const unsigned char *d, size_t len)
{
    size_t fl = 0;
    unsigned char *fx = mjpeg_fix(d, len, &fl);
    image *im = fx ? img_load_mem(fx, (int)fl) : img_load_mem(d, (int)len);
    free(fx);
    return im;
}

static unsigned char clamp8(int v) { return (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v); }

static image *from_yuyv(const unsigned char *d, int w, int h, int stride)
{
    image *im = image_new(w, h);
    if (!im) return NULL;
    for (int y = 0; y < h; y++) {
        const unsigned char *s = d + (size_t)y * stride;
        unsigned char *p = im->px + (size_t)y * w * 3;
        for (int x = 0; x + 1 < w; x += 2, s += 4) {          /* Y0 U Y1 V, BT.601 studio range */
            int u = s[1] - 128, v = s[3] - 128;
            for (int k = 0; k < 2; k++) {
                int c = 298 * (s[k * 2] - 16);
                *p++ = clamp8((c + 409 * v + 128) >> 8);
                *p++ = clamp8((c - 100 * u - 208 * v + 128) >> 8);
                *p++ = clamp8((c + 516 * u + 128) >> 8);
            }
        }
    }
    return im;
}

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do r = ioctl(fd, req, arg); while (r == -1 && errno == EINTR);
    return r;
}

#define MAXCAM 16
static int v4l_list(char paths[][32], char names[][64])
{
    int n = 0;
    for (int i = 0; i < 64 && n < MAXCAM; i++) {
        char p[32]; snprintf(p, sizeof p, "/dev/video%d", i);
        int fd = open(p, O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;
        struct v4l2_capability cap; memset(&cap, 0, sizeof cap);
        if (xioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
            unsigned caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
            if ((caps & V4L2_CAP_VIDEO_CAPTURE) && (caps & V4L2_CAP_STREAMING)) {   /* (not the metadata nodes) */
                snprintf(paths[n], 32, "%s", p);
                snprintf(names[n], 64, "%.63s", (const char *)cap.card);
                n++;
            }
        }
        close(fd);
    }
    return n;
}

static void cam_run(int idx)
{
    char paths[MAXCAM][32], names[MAXCAM][64], msg[160];
    int n = v4l_list(paths, names);
    if (n == 0) { set_state(CAM_ERROR, "No camera found", 0, 0); return; }
    idx = wrap(idx, n);
    int fd = open(paths[idx], O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        snprintf(msg, sizeof msg, "%s: %s", names[idx], errno == EBUSY ? "busy (another program uses it?)" : strerror(errno));
        set_state(CAM_ERROR, msg, idx, n); return;
    }
    /* MJPEG gives the larger pictures (800x600 for PD and DRM); YUYV 640x480 otherwise */
    struct v4l2_format f; memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    f.fmt.pix.width = 1024; f.fmt.pix.height = 768;
    f.fmt.pix.pixelformat = V4L2_PIX_FMT_MJPEG; f.fmt.pix.field = V4L2_FIELD_ANY;
    if (xioctl(fd, VIDIOC_S_FMT, &f) != 0 || f.fmt.pix.pixelformat != V4L2_PIX_FMT_MJPEG) {
        memset(&f, 0, sizeof f);
        f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        f.fmt.pix.width = 640; f.fmt.pix.height = 480;
        f.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV; f.fmt.pix.field = V4L2_FIELD_ANY;
        if (xioctl(fd, VIDIOC_S_FMT, &f) != 0 || f.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV) {
            snprintf(msg, sizeof msg, "%s: picture format not supported (needs MJPEG or YUYV)", names[idx]);
            set_state(CAM_ERROR, msg, idx, n); close(fd); return;
        }
    }
    int mjpeg = f.fmt.pix.pixelformat == V4L2_PIX_FMT_MJPEG;
    int w = (int)f.fmt.pix.width, h = (int)f.fmt.pix.height;
    int stride = f.fmt.pix.bytesperline ? (int)f.fmt.pix.bytesperline : w * 2;

    struct v4l2_requestbuffers rb; memset(&rb, 0, sizeof rb);
    rb.count = 4; rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; rb.memory = V4L2_MEMORY_MMAP;
    void *mem[8]; size_t mlen[8]; unsigned nb = 0;
    int ok = xioctl(fd, VIDIOC_REQBUFS, &rb) == 0 && rb.count >= 2;
    if (ok && rb.count > 8) rb.count = 8;
    for (unsigned i = 0; ok && i < rb.count; i++) {
        struct v4l2_buffer b; memset(&b, 0, sizeof b);
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; b.memory = V4L2_MEMORY_MMAP; b.index = i;
        if (xioctl(fd, VIDIOC_QUERYBUF, &b) != 0) { ok = 0; break; }
        mem[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, b.m.offset);
        if (mem[i] == MAP_FAILED) { ok = 0; break; }
        mlen[i] = b.length; nb++;
        if (xioctl(fd, VIDIOC_QBUF, &b) != 0) { ok = 0; break; }
    }
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ok && xioctl(fd, VIDIOC_STREAMON, &type) != 0) ok = 0;
    if (!ok) {
        snprintf(msg, sizeof msg, "%s: cannot start (%s)", names[idx], errno == EBUSY ? "busy" : strerror(errno));
        set_state(CAM_ERROR, msg, idx, n);
    }
    double last = 0, t0 = now_ms();
    int bad = 0;
    while (ok && atomic_load(&run)) {
        fd_set fs; FD_ZERO(&fs); FD_SET(fd, &fs);
        struct timeval tv = { 0, 200000 };
        int r = select(fd + 1, &fs, NULL, NULL, &tv);
        if (r < 0 && errno != EINTR) { set_state(CAM_ERROR, "Camera stopped", idx, n); break; }
        if (r <= 0) {
            if (now_ms() - t0 > 5000 && last == 0) { snprintf(msg, sizeof msg, "%s: no picture", names[idx]); set_state(CAM_ERROR, msg, idx, n); break; }
            continue;
        }
        struct v4l2_buffer b; memset(&b, 0, sizeof b);
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; b.memory = V4L2_MEMORY_MMAP;
        if (xioctl(fd, VIDIOC_DQBUF, &b) != 0) {
            if (errno == EAGAIN) continue;
            snprintf(msg, sizeof msg, "%s: disconnected", names[idx]); set_state(CAM_ERROR, msg, idx, n); break;
        }
        double t = now_ms();
        if (b.index < nb && t - last >= FRAME_MS && !(b.flags & V4L2_BUF_FLAG_ERROR)) {
            image *im = mjpeg ? from_mjpeg(mem[b.index], b.bytesused) : (b.bytesused >= (unsigned)(stride * h) ? from_yuyv(mem[b.index], w, h, stride) : NULL);
            if (im) { publish(im, names[idx], idx, n); last = t; bad = 0; }
            else if (++bad > 60 && last == 0) { snprintf(msg, sizeof msg, "%s: unreadable pictures", names[idx]); set_state(CAM_ERROR, msg, idx, n); xioctl(fd, VIDIOC_QBUF, &b); break; }
        }
        xioctl(fd, VIDIOC_QBUF, &b);
    }
    xioctl(fd, VIDIOC_STREAMOFF, &type);
    for (unsigned i = 0; i < nb; i++) munmap(mem[i], mlen[i]);
    close(fd);
}
#endif

#ifdef _WIN32
/* ---- Windows: Media Foundation ------------------------------------------------------ */

typedef HRESULT (WINAPI *fn_MFStartup)(ULONG, DWORD);
typedef HRESULT (WINAPI *fn_MFShutdown)(void);
typedef HRESULT (WINAPI *fn_MFCreateAttributes)(IMFAttributes **, UINT32);
typedef HRESULT (WINAPI *fn_MFCreateMediaType)(IMFMediaType **);
typedef HRESULT (WINAPI *fn_MFEnumDeviceSources)(IMFAttributes *, IMFActivate ***, UINT32 *);
typedef HRESULT (WINAPI *fn_MFCreateSourceReaderFromMediaSource)(IMFMediaSource *, IMFAttributes *, IMFSourceReader **);

static fn_MFStartup pStartup;
static fn_MFShutdown pShutdown;
static fn_MFCreateAttributes pCreateAttributes;
static fn_MFCreateMediaType pCreateMediaType;
static fn_MFEnumDeviceSources pEnumDeviceSources;
static fn_MFCreateSourceReaderFromMediaSource pCreateReader;

static int mf_load(void)
{
    static int done = 0, ok = 0;
    if (done) return ok;
    done = 1;
    HMODULE plat = LoadLibraryA("mfplat.dll"), mf = LoadLibraryA("mf.dll"), rw = LoadLibraryA("mfreadwrite.dll");
    if (!plat || !mf || !rw) return 0;
    pStartup = (fn_MFStartup)(void (*)(void))GetProcAddress(plat, "MFStartup");
    pShutdown = (fn_MFShutdown)(void (*)(void))GetProcAddress(plat, "MFShutdown");
    pCreateAttributes = (fn_MFCreateAttributes)(void (*)(void))GetProcAddress(plat, "MFCreateAttributes");
    pCreateMediaType = (fn_MFCreateMediaType)(void (*)(void))GetProcAddress(plat, "MFCreateMediaType");
    pEnumDeviceSources = (fn_MFEnumDeviceSources)(void (*)(void))GetProcAddress(mf, "MFEnumDeviceSources");
    pCreateReader = (fn_MFCreateSourceReaderFromMediaSource)(void (*)(void))GetProcAddress(rw, "MFCreateSourceReaderFromMediaSource");
    ok = pStartup && pShutdown && pCreateAttributes && pCreateMediaType && pEnumDeviceSources && pCreateReader;
    return ok;
}

#define VSTREAM ((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM)

static void frame_size(IMFMediaType *mt, int *w, int *h)
{
    UINT64 v = 0;
    *w = *h = 0;
    if (SUCCEEDED(IMFMediaType_GetUINT64(mt, &MF_MT_FRAME_SIZE, &v))) { *w = (int)(v >> 32); *h = (int)(v & 0xffffffffu); }
}

/* the camera's own format closest above 640x480 (not more than full HD) */
static void pick_native(IMFSourceReader *rd)
{
    IMFMediaType *mt, *best = NULL;
    double bs = 1e18;
    for (DWORD i = 0; i < 200 && SUCCEEDED(IMFSourceReader_GetNativeMediaType(rd, VSTREAM, i, &mt)); i++) {
        int w, h; frame_size(mt, &w, &h);
        double s = (w >= 640 && h >= 480 && w <= 1920) ? (double)w * h : w > 1920 ? 1e15 : 1e16 - (double)w * h;
        if (w > 0 && h > 0 && s < bs) { bs = s; if (best) IMFMediaType_Release(best); best = mt; }
        else IMFMediaType_Release(mt);
    }
    if (best) { IMFSourceReader_SetCurrentMediaType(rd, VSTREAM, NULL, best); IMFMediaType_Release(best); }
}

static image *from_bgrx(const BYTE *p, LONG pitch, int w, int h)
{
    image *im = image_new(w, h);
    if (!im) return NULL;
    for (int y = 0; y < h; y++) {
        const BYTE *s = p + (LONG_PTR)y * pitch;
        unsigned char *d = im->px + (size_t)y * w * 3;
        for (int x = 0; x < w; x++, s += 4) { *d++ = s[2]; *d++ = s[1]; *d++ = s[0]; }
    }
    return im;
}

static image *sample_image(IMFSample *smp, int w, int h, LONG def_stride)
{
    IMFMediaBuffer *buf = NULL;
    image *im = NULL;
    if (FAILED(IMFSample_ConvertToContiguousBuffer(smp, &buf))) return NULL;
    IMF2DBuffer *b2 = NULL;
    BYTE *p; LONG pitch;
    if (SUCCEEDED(IMFMediaBuffer_QueryInterface(buf, &IID_IMF2DBuffer, (void **)&b2)) && SUCCEEDED(IMF2DBuffer_Lock2D(b2, &p, &pitch))) {
        im = from_bgrx(p, pitch, w, h);
        IMF2DBuffer_Unlock2D(b2);
    } else {
        DWORD len = 0;
        if (SUCCEEDED(IMFMediaBuffer_Lock(buf, &p, NULL, &len))) {
            LONG st = def_stride ? def_stride : w * 4;
            if (len >= (DWORD)(w * 4) * (DWORD)h) im = st < 0 ? from_bgrx(p + (size_t)(-st) * (h - 1), st, w, h) : from_bgrx(p, st, w, h);
            IMFMediaBuffer_Unlock(buf);
        }
    }
    if (b2) IMF2DBuffer_Release(b2);
    IMFMediaBuffer_Release(buf);
    return im;
}

static void cam_run(int idx)
{
    char name[128] = "", msg[200];
    if (!mf_load()) { set_state(CAM_ERROR, "No Media Foundation (Windows N: install the Media Feature Pack)", 0, 0); return; }
    HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(pStartup(MF_VERSION, MFSTARTUP_LITE))) { set_state(CAM_ERROR, "Media Foundation does not start", 0, 0); if (SUCCEEDED(co)) CoUninitialize(); return; }
    IMFAttributes *a = NULL;
    IMFActivate **devs = NULL;
    UINT32 n = 0;
    IMFMediaSource *src = NULL;
    IMFSourceReader *rd = NULL;
    if (SUCCEEDED(pCreateAttributes(&a, 1))) {
        IMFAttributes_SetGUID(a, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
        if (FAILED(pEnumDeviceSources(a, &devs, &n))) n = 0;
        IMFAttributes_Release(a); a = NULL;
    }
    if (n == 0) { set_state(CAM_ERROR, "No camera found", 0, 0); goto out; }
    idx = wrap(idx, (int)n);
    {
        WCHAR *wn = NULL; UINT32 wl = 0;
        if (SUCCEEDED(IMFActivate_GetAllocatedString(devs[idx], &MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &wn, &wl)) && wn) {
            WideCharToMultiByte(CP_UTF8, 0, wn, -1, name, (int)sizeof name, NULL, NULL);
            CoTaskMemFree(wn);
        }
        if (!name[0]) snprintf(name, sizeof name, "Camera %d", idx + 1);
    }
    if (FAILED(IMFActivate_ActivateObject(devs[idx], &IID_IMFMediaSource, (void **)&src)) || !src) {
        snprintf(msg, sizeof msg, "%s: cannot open (busy, or no permission: Settings > Privacy > Camera)", name);
        set_state(CAM_ERROR, msg, idx, (int)n); goto out;
    }
    /* the reader converts the camera's format (YUY2, NV12, MJPEG ...) to RGB32 */
    for (int adv = 1; adv >= 0 && !rd; adv--) {
        if (FAILED(pCreateAttributes(&a, 1))) break;
        IMFAttributes_SetUINT32(a, adv ? &MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING : &MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        if (FAILED(pCreateReader(src, a, &rd))) rd = NULL;
        IMFAttributes_Release(a); a = NULL;
    }
    if (!rd) { snprintf(msg, sizeof msg, "%s: cannot read pictures", name); set_state(CAM_ERROR, msg, idx, (int)n); goto out; }
    pick_native(rd);
    {
        IMFMediaType *ot = NULL;
        HRESULT hr = pCreateMediaType(&ot);
        if (SUCCEEDED(hr)) {
            IMFMediaType_SetGUID(ot, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
            IMFMediaType_SetGUID(ot, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
            hr = IMFSourceReader_SetCurrentMediaType(rd, VSTREAM, NULL, ot);
            IMFMediaType_Release(ot);
        }
        if (FAILED(hr)) { snprintf(msg, sizeof msg, "%s: picture format not supported", name); set_state(CAM_ERROR, msg, idx, (int)n); goto out; }
    }
    int w = 0, h = 0; LONG def_stride = 0;
    {
        IMFMediaType *ct = NULL;
        if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(rd, VSTREAM, &ct))) {
            UINT32 s = 0;
            frame_size(ct, &w, &h);
            if (SUCCEEDED(IMFMediaType_GetUINT32(ct, &MF_MT_DEFAULT_STRIDE, &s))) def_stride = (LONG)s;
            IMFMediaType_Release(ct);
        }
    }
    double last = 0, t0 = now_ms();
    while (atomic_load(&run)) {
        DWORD si = 0, fl = 0; LONGLONG ts = 0; IMFSample *smp = NULL;
        HRESULT hr = IMFSourceReader_ReadSample(rd, VSTREAM, 0, &si, &fl, &ts, &smp);
        if (FAILED(hr) || (fl & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM))) {
            if (smp) IMFSample_Release(smp);
            snprintf(msg, sizeof msg, "%s: %s", name, last == 0 ? "no picture" : "disconnected");
            set_state(CAM_ERROR, msg, idx, (int)n); break;
        }
        if (fl & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            IMFMediaType *ct = NULL;
            if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(rd, VSTREAM, &ct))) { frame_size(ct, &w, &h); IMFMediaType_Release(ct); }
        }
        if (!smp) {
            if (last == 0 && now_ms() - t0 > 8000) { snprintf(msg, sizeof msg, "%s: no picture", name); set_state(CAM_ERROR, msg, idx, (int)n); break; }
            continue;
        }
        double t = now_ms();
        if (w > 0 && h > 0 && t - last >= FRAME_MS) {
            image *im = sample_image(smp, w, h, def_stride);
            if (im) { publish(im, name, idx, (int)n); last = t; }
        }
        IMFSample_Release(smp);
    }
out:
    if (rd) IMFSourceReader_Release(rd);
    if (src) { IMFMediaSource_Shutdown(src); IMFMediaSource_Release(src); }
    for (UINT32 i = 0; i < n; i++) IMFActivate_Release(devs[i]);
    if (devs) CoTaskMemFree(devs);
    pShutdown();
    if (SUCCEEDED(co)) CoUninitialize();
}
#endif

/* ---- common ---------------------------------------------------------------------------- */

static void *cam_thread(void *u)
{
    (void)u;
    cam_run(want_idx);
    return NULL;
}

void cam_start(int idx)
{
    cam_stop();
    want_idx = idx;
    set_state(CAM_STARTING, "", idx, 0);
    atomic_store(&run, 1);
    if (pthread_create(&th, NULL, cam_thread, NULL) == 0) th_up = 1;
    else set_state(CAM_ERROR, "Cannot start the camera thread", 0, 0);
}

void cam_stop(void)
{
    atomic_store(&run, 0);
    if (th_up) { pthread_join(th, NULL); th_up = 0; }
    pthread_mutex_lock(&cm);
    image_free(frame); frame = NULL;
    st = CAM_OFF; st_name[0] = 0;
    pthread_mutex_unlock(&cm);
}

int cam_state(char *name, size_t n, int *idx, int *count)
{
    pthread_mutex_lock(&cm);
    int s = st;
    if (name && n) snprintf(name, n, "%s", st_name);
    if (idx) *idx = st_idx;
    if (count) *count = st_count;
    pthread_mutex_unlock(&cm);
    return s;
}

image *cam_frame(unsigned *gen)
{
    image *im = NULL;
    pthread_mutex_lock(&cm);
    if (frame && frame_gen != *gen) {
        im = image_new(frame->w, frame->h);
        if (im) { memcpy(im->px, frame->px, (size_t)frame->w * frame->h * 3); *gen = frame_gen; }
    }
    pthread_mutex_unlock(&cm);
    return im;
}
