#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define K3_MAX_FRAME_BYTES (16 * 1024 * 1024)
// DRM 与编码器之间用时间戳最高位标记本次采样未观察到主平面切换。
#define K3_SAME_FB (UINT64_C(1) << 63)

// 会话进程到编码器的本地通知。延迟 0 表示输入活动，UINT64_MAX 表示请求关键帧。
struct FrameReport {
    uint64_t delay, decoded, pts;
};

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

// 以 kbps 为单位。0 由画面规格或用户给出的另一项预算确定。
static inline int wan_rates(int width, int height, int fps, int *target, int *maximum)
{
    if (!valid_mode(width, height, fps) ||
        (*target && (*target < 128 || *target > 200000)) ||
        (*maximum && (*maximum < 128 || *maximum > 200000))) return 0;
    if (!*target) {
        int pixels = width * height;
        int base = pixels <= 1280 * 720 ? 1500 : pixels <= 1920 * 1080 ? 3000 :
                   pixels <= 2560 * 1440 ? 5000 : 10000;
        *target = base * (fps * 2 + 30) / 90;
        if (*maximum && *target > *maximum) *target = *maximum;
    }
    if (!*maximum) {
        *maximum = *target + *target / 2;
        if (*maximum > 200000) *maximum = 200000;
    }
    return *target <= *maximum;
}

static inline int parse_wan_rates(int width, int height, int fps, const char *goal,
                                  const char *limit, int *target, int *maximum)
{
    return strlen(goal) <= 6 && strlen(limit) <= 6 &&
           !goal[strspn(goal, "0123456789")] && !limit[strspn(limit, "0123456789")] &&
           sscanf(goal, "%d", target) == 1 && sscanf(limit, "%d", maximum) == 1 &&
           wan_rates(width, height, fps, target, maximum);
}

static inline int parse_mode(const char *size, const char *rate, int *width, int *height, int *fps)
{
    char extra;
    return !size[strspn(size, "0123456789x")] && !rate[strspn(rate, "0123456789")] &&
           sscanf(size, "%4dx%4d%c", width, height, &extra) == 2 &&
           sscanf(rate, "%3d%c", fps, &extra) == 1 && valid_mode(*width, *height, *fps);
}
