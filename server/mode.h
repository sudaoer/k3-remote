#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define K3_MAX_FRAME_BYTES (16 * 1024 * 1024)

enum VideoCodec {
    K3_INVALID = 0, K3_H264 = 1, K3_HEVC = 2, K3_VP8 = 3, K3_VP9 = 4, K3_MJPEG = 5
};

static inline enum VideoCodec parse_codec(const char *name)
{
    if (!strcmp(name, "h264")) return K3_H264;
    if (!strcmp(name, "h265") || !strcmp(name, "hevc")) return K3_HEVC;
    if (!strcmp(name, "vp8")) return K3_VP8;
    if (!strcmp(name, "vp9")) return K3_VP9;
    if (!strcmp(name, "mjpeg")) return K3_MJPEG;
    return K3_INVALID;
}

static inline int valid_codec(int codec, int width, int height)
{
    return codec >= K3_H264 && codec <= K3_MJPEG &&
           (codec != K3_VP8 || (width <= 2048 && height <= 2048));
}

static inline int valid_mode(int width, int height, int fps)
{
    if (width < 360 || width > 4096 || height < 360 || height > 4096 ||
        ((width | height) & 1) || fps < 1 || fps > 240)
        return 0;
    int64_t pixels = width * height;
    return pixels >= 640 * 360 && pixels <= 4096 * 2160 &&
           pixels * fps <= 4096 * 2160 * 60;
}

static inline int parse_mode(const char *size, const char *rate, int *width, int *height, int *fps)
{
    char extra;
    return !size[strspn(size, "0123456789x")] && !rate[strspn(rate, "0123456789")] &&
           sscanf(size, "%4dx%4d%c", width, height, &extra) == 2 &&
           sscanf(rate, "%3d%c", fps, &extra) == 1 && valid_mode(*width, *height, *fps);
}
