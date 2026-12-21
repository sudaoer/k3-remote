#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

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
