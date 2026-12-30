#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windowsx.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}

#include "../server/mode.h"
#include "video.h"
#include "session.h"

using Byte = unsigned char;
static SOCKET conn = INVALID_SOCKET;
static SOCKET sound = INVALID_SOCKET;
static SOCKET datagram = INVALID_SOCKET;
static uint64_t videoToken, decodedBytes;
static bool wan;
static int64_t audioDelayUs;

static int64_t nowUs() {
    using namespace std::chrono;
    return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

struct VideoClock {
    std::atomic<int64_t> offsetUs{};
    int64_t lastPts{};

    void update(int64_t pts) {
        if (pts <= lastPts) return;
        // 只用新提交的画面校时，平滑单帧抖动，长时间停绘后重新对齐。
        auto offset = nowUs() - pts;
        if (lastPts && pts - lastPts < 500000) {
            auto previous = offsetUs.load();
            offset = previous + std::clamp<int64_t>((offset - previous) / 8, -2000, 2000);
        }
        lastPts = pts;
        offsetUs.store(offset);
    }
};

static VideoClock videoClock;
static int width, height, fps;
static AVCodecID codecId;
struct Frame {
    std::shared_ptr<AVFrame> gpu;
    int64_t pts{};
    int w{}, h{};
    std::vector<Byte> pixels;
};
static Frame current;
static std::mutex frameLock;
static bool keys[256], buttons[4];
static HWND captured;
static HHOOK keyboardHook;
static int wheelDelta;
static constexpr UINT streamEnd = WM_APP + 1;
static constexpr UINT capturedKey = WM_APP + 2;
static constexpr UINT inputReady = WM_APP + 4;
static constexpr UINT ttyBase = 0x1000;
static constexpr UINT originalSize = 0x1100;
static constexpr UINT absoluteMode = 0x1110;
static constexpr UINT relativeMode = 0x1120;
static bool fullscreen, relativeMouse;

static thread_local const std::atomic_bool *startupCancel;
static std::atomic_bool closing;

static bool waitSocket(SOCKET socket, short events) {
    WSAPOLLFD fd{socket, events, 0};
    auto deadline = GetTickCount64() + 10000;
    // 静音期间音频连接可以一直空闲，退出时仍要唤醒接收线程。
    bool idleAudio = socket == sound && events == POLLRDNORM;
    while (!closing && (!startupCancel || !*startupCancel) &&
           (idleAudio || GetTickCount64() < deadline)) {
        int result = WSAPoll(&fd, 1, 100);
        if (result) return result > 0 && (fd.revents & events);
    }
    return false;
}

static bool receiveAll(SOCKET socket, void *buffer, int size) {
    auto data = static_cast<char *>(buffer);
    while (size > 0) {
        if ((startupCancel || wan || socket == sound) && !waitSocket(socket, POLLRDNORM)) return false;
        int n = recv(socket, data, size, 0);
        if (n == SOCKET_ERROR && wan && WSAGetLastError() == WSAEWOULDBLOCK) continue;
        if (n <= 0) return false;
        data += n;
        size -= n;
    }
    return true;
}

static bool receiveCursor(SOCKET socket, uint64_t bytes);
#include "audio.h"
#include "udp_video.h"

static bool connectTo(SOCKET &conn, const wchar_t *host, const wchar_t *port) {
    ADDRINFOW hints{}, *list;
    hints.ai_socktype = SOCK_STREAM;
    if (GetAddrInfoW(host, port, &hints, &list)) return false;
    for (auto p = list; p; p = p->ai_next) {
        // 允许视频线程阻塞接收时，窗口线程仍能发送输入。
        conn = WSASocketW(p->ai_family, SOCK_STREAM, IPPROTO_TCP, nullptr, 0,
                          WSA_FLAG_NO_HANDLE_INHERIT | WSA_FLAG_OVERLAPPED);
        if (conn == INVALID_SOCKET) continue;
        u_long mode = 1;
        if (startupCancel) ioctlsocket(conn, FIONBIO, &mode);
        bool connected = !connect(conn, p->ai_addr, int(p->ai_addrlen));
        if (startupCancel) {
            if (!connected && WSAGetLastError() == WSAEWOULDBLOCK)
                connected = waitSocket(conn, POLLWRNORM);
            mode = 0;
            ioctlsocket(conn, FIONBIO, &mode);
        }
        if (connected) break;
        closesocket(conn);
        conn = INVALID_SOCKET;
    }
    FreeAddrInfoW(list);
    if (conn == INVALID_SOCKET) return false;
    int timeout = 10000, enabled = 1;
    setsockopt(conn, SOL_SOCKET, SO_SNDTIMEO, (char*)&timeout, sizeof(timeout));
    setsockopt(conn, IPPROTO_TCP, TCP_NODELAY, (char*)&enabled, sizeof(enabled));
    return true;
}

static bool connectVideo() {
    resetAudioQueue();
    sockaddr_in peer{};
    int size = sizeof peer, buffer = 4 * 1024 * 1024;
    uint64_t token;
    if (getpeername(conn, reinterpret_cast<sockaddr *>(&peer), &size) ||
        !receiveAll(conn, &token, sizeof token)) return false;
    datagram = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0,
                          WSA_FLAG_NO_HANDLE_INHERIT | WSA_FLAG_OVERLAPPED);
    if (datagram == INVALID_SOCKET || connect(datagram, reinterpret_cast<sockaddr *>(&peer), size))
        return false;
    setsockopt(datagram, SOL_SOCKET, SO_RCVBUF, (char *)&buffer, sizeof buffer);
    videoToken = _byteswap_uint64(token);
    decodedBytes = 0;
    for (int i = 0; i < 3; ++i)
        if (send(datagram, reinterpret_cast<const char *>(&token), sizeof token, 0) != sizeof token)
            return false;
    return true;
}

static bool handshake() {
    int timeout = 10000;
    setsockopt(conn, SOL_SOCKET, SO_RCVTIMEO, (char*)&timeout, sizeof(timeout));
    uint64_t stamp;
    Byte hdr[10];
    if (!receiveAll(conn, hdr, sizeof hdr)) return false;
    bool udp = !memcmp(hdr, "K3R6", 4);
    wan = udp || !memcmp(hdr, "K3R5", 4);
    if (!wan && memcmp(hdr, "K3R4", 4)) return false;
    width = hdr[4] * 256 + hdr[5];
    height = hdr[6] * 256 + hdr[7];
    fps = hdr[8];
    if (!valid_mode(width, height, fps) || !valid_codec(hdr[9], width, height)) return false;
    switch (hdr[9]) {
        case K3_H264:  codecId = AV_CODEC_ID_H264;  break;
        case K3_HEVC:  codecId = AV_CODEC_ID_HEVC;  break;
        case K3_VP8:   codecId = AV_CODEC_ID_VP8;   break;
        case K3_VP9:   codecId = AV_CODEC_ID_VP9;   break;
        case K3_MJPEG: codecId = AV_CODEC_ID_MJPEG; break;
        default: return false;
    }
    if (!receiveAll(conn, &stamp, sizeof stamp)) return false;
    if (udp && ((codecId != AV_CODEC_ID_H264 && codecId != AV_CODEC_ID_HEVC) || !connectVideo()))
        return false;
    videoClock.offsetUs = nowUs() - int64_t(_byteswap_uint64(stamp));
    // 按帧周期在 30 Hz 的 50 ms 和 60 Hz 的 15 ms 之间线性插值，区间外沿用端点。
    audioDelayUs = std::clamp(15000 + 35000 * (60 - fps) / fps, 15000, 50000);
    return true;
}

// 音频连接的反向通道由解码线程独占，键鼠事件不必与反馈拼包。
static bool sendFeedback(uint64_t pts) {
    uint64_t feedback[] = {_byteswap_uint64(pts), _byteswap_uint64(decodedBytes)};
    int size = datagram == INVALID_SOCKET ? 8 : 16;
    for (int i = 0; i < size;) {
        int n = send(sound, reinterpret_cast<const char *>(feedback) + i, size - i, 0);
        if (n <= 0) return false;
        i += n;
    }
    return true;
}

struct Decoder {
    Video video;
    UdpVideo udp;
    int64_t lastFeedback{};
    AVCodecContext *context{};
    AVPacket *packet = av_packet_alloc();
    AVFrame *decoded = av_frame_alloc();
    SwsContext *scale{};

    ~Decoder() {
        sws_free_context(&scale);
        av_frame_free(&decoded);
        av_packet_free(&packet);
        avcodec_free_context(&context);
    }

    bool start(bool display) {
        const AVCodec *codec = avcodec_find_decoder(codecId);
        if (!codec || !packet || !decoded) return false;
        context = avcodec_alloc_context3(codec);
        if (!context) return false;
        context->thread_count = 1;
        context->flags |= AV_CODEC_FLAG_LOW_DELAY;
        if (display && codecId != AV_CODEC_ID_VP8 && codecId != AV_CODEC_ID_MJPEG)
            video.enable(context, width, height, fps);
        return avcodec_open2(context, codec, nullptr) == 0;
    }

    bool readFrame(Frame& frame) {
        for (;;) {
            int result = avcodec_receive_frame(context, decoded);
            if (result == 0) break;
            if (result != AVERROR(EAGAIN)) return false;

            if (datagram != INVALID_SOCKET) {
                if (!udp.read(datagram, videoToken, packet, []{ return sendFeedback(0); })) return false;
                decodedBytes += packet->size;
            } else {
                uint32_t length;
                uint64_t stamp;
                if (!receiveAll(conn, &stamp, sizeof stamp) || !receiveAll(conn, &length, sizeof length)) return false;
                length = ntohl(length);
                if (!length || length > K3_MAX_FRAME_BYTES || av_new_packet(packet, length) < 0)
                    return false;
                packet->pts = _byteswap_uint64(stamp);
                if (!receiveAll(conn, packet->data, packet->size)) return false;
            }
            // VP9 Profile 0 关键帧可切换尺寸，先释放旧尺寸的 D3D11 参考纹理。
            if (codecId == AV_CODEC_ID_VP9 && context->pix_fmt == AV_PIX_FMT_D3D11 &&
                (packet->data[0] & 0xfc) == 0x80)
                avcodec_flush_buffers(context);
            result = avcodec_send_packet(context, packet);
            av_packet_unref(packet);
            if (result < 0) return false;
        }
        frame.pts = decoded->pts;
        if (wan) {
            auto now = nowUs();
            if (now - lastFeedback >= (datagram == INVALID_SOCKET ? 50000 : 15000)) {
                if (!sendFeedback(frame.pts)) return false;
                lastFeedback = now;
            }
        }
        frame.w = decoded->width;
        frame.h = decoded->height;
        if (frame.w <= 0 || frame.h <= 0 || frame.w > 8192 || frame.h > 8192) return false;
        // K3 的 BGRA 输入按全范围 BT.709 转换，HEVC、VP8 和 JPEG 的码流标记与实测不一致。
        if (codecId != AV_CODEC_ID_H264) {
            decoded->colorspace = AVCOL_SPC_BT709;
            decoded->color_range = AVCOL_RANGE_JPEG;
        }
        if (decoded->format == AV_PIX_FMT_D3D11) {
            frame.gpu = Video::retain(decoded);
            return bool(frame.gpu);
        }
        frame.gpu.reset();
        auto format = static_cast<AVPixelFormat>(decoded->format);
        if (format == AV_PIX_FMT_YUVJ422P) format = AV_PIX_FMT_YUV422P;
        scale = sws_getCachedContext(scale, frame.w, frame.h, format,
            frame.w, frame.h, AV_PIX_FMT_BGRA, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        if (!scale) return false;
        if (decoded->color_range == AVCOL_RANGE_JPEG) {
            const int *matrix = sws_getCoefficients(SWS_CS_ITU709);
            if (sws_setColorspaceDetails(scale, matrix, 1, matrix, 1, 0, 1 << 16, 1 << 16) < 0)
                return false;
        }
        frame.pixels.resize(size_t(frame.w) * frame.h * 4);
        Byte *dest[] = {frame.pixels.data(), nullptr, nullptr, nullptr};
        int stride[] = {frame.w * 4, 0, 0, 0};
        return sws_scale(scale, decoded->data, decoded->linesize, 0, decoded->height,
                         dest, stride) == frame.h;
    }
};

static std::optional<Decoder> decoder;

using InputPacket = std::array<Byte, 8>;
static std::deque<InputPacket> pendingInput;
static int inputOffset;
static bool inputFailed;

static void failInput(HWND window) {
    inputFailed = true;
    PostMessageW(window, streamEnd, 0, 0);
}

static bool sendInput(HWND window, const InputPacket &data) {
    while (inputOffset < int(data.size())) {
        int sent = send(conn, reinterpret_cast<const char *>(data.data()) + inputOffset,
                        int(data.size()) - inputOffset, 0);
        if (sent <= 0) {
            if (!wan || sent == 0 || WSAGetLastError() != WSAEWOULDBLOCK) failInput(window);
            return false;
        }
        inputOffset += sent;
    }
    inputOffset = 0;
    return true;
}

static void event(HWND window, Byte type, bool down, int x, int y = 0) {
    auto packet = [=](int a, int b) {
        return InputPacket{type, Byte(down), Byte(a >> 8), Byte(a), Byte(b >> 8), Byte(b), 0, 0};
    };
    auto data = packet(x, y);
    if (inputFailed) return;
    if (pendingInput.empty() && (sendInput(window, data) || inputFailed)) return;
    // 只合并尚未开始发送的相邻移动。绝对坐标取最新值，相对位移累加。
    if (!pendingInput.empty() && (pendingInput.size() > 1 || !inputOffset)) {
        auto &tail = pendingInput.back();
        if (type == 1 && tail[0] == 1) {
            tail = data;
            return;
        }
        if (type == 4 && tail[0] == 4) {
            x += int16_t(tail[2] * 256 + tail[3]);
            y += int16_t(tail[4] * 256 + tail[5]);
            if (x == int16_t(x) && y == int16_t(y)) {
                tail = packet(x, y);
                return;
            }
        }
    }
    if (pendingInput.size() >= 256) {
        failInput(window);
    } else {
        pendingInput.push_back(data);
    }
}

static void relativeMotion(HWND window, const RAWMOUSE &mouse) {
    if (mouse.usFlags & MOUSE_MOVE_ABSOLUTE) return;
    LONG dx = mouse.lLastX, dy = mouse.lLastY;
    while ((dx || dy) && !inputFailed) {
        int x = std::clamp<LONG>(dx, INT16_MIN, INT16_MAX);
        int y = std::clamp<LONG>(dy, INT16_MIN, INT16_MAX);
        event(window, 4, false, x, y);
        dx -= x;
        dy -= y;
    }
}

static int keycode(LPARAM param) {
    int scan = (param >> 16) & 255;
    if (!(param & (1 << 24))) return scan > 0 && scan <= 88 ? scan + 8 : 0;
    switch (scan) {
        case 0x1c: return 104;
        case 0x1d: return 105;
        case 0x35: return 106;
        case 0x37: return 107;
        case 0x38: return 108;
        case 0x47: return 110;
        case 0x48: return 111;
        case 0x49: return 112;
        case 0x4b: return 113;
        case 0x4d: return 114;
        case 0x4f: return 115;
        case 0x50: return 116;
        case 0x51: return 117;
        case 0x52: return 118;
        case 0x53: return 119;
        case 0x5b: return 133;
        case 0x5c: return 134;
        case 0x5d: return 135;
        default: return 0;
    }
}

static LRESULT CALLBACK captureKeyboard(int code, WPARAM msg, LPARAM data) {
    if (code == HC_ACTION && captured && GetForegroundWindow() == captured) {
        auto &key = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
        LPARAM scan = (key.scanCode & 255) << 16;
        if (key.vkCode == VK_RSHIFT) scan = 0x36 << 16;
        else if (key.vkCode == VK_LSHIFT) scan = 0x2a << 16;
        else if (key.flags & LLKHF_EXTENDED) scan |= 1 << 24;
        if (PostMessageW(captured, capturedKey, msg, scan)) return 1;
    }
    return CallNextHookEx(nullptr, code, msg, data);
}

static SIZE fitFrame(int w, int h, int sourceW, int sourceH) {
    int scaledW = MulDiv(h, sourceW, sourceH);
    int scaledH = MulDiv(w, sourceH, sourceW);
    // 拖动时任一轴都可能已按比例取整，再次适配窗口和绘制时保留该尺寸。
    if (scaledW != w && scaledH != h) {
        w = std::min(w, scaledW);
        h = std::min(h, scaledH);
    }
    return {std::max(1, w), std::max(1, h)};
}

static RECT frameRect(const RECT &client, int sourceW, int sourceH) {
    auto [w, h] = fitFrame(client.right, client.bottom, sourceW, sourceH);
    int x = (client.right - w) / 2, y = (client.bottom - h) / 2;
    return {x, y, x + w, y + h};
}

#include "cursor.h"

static bool rawMouse(HWND target) {
    static HWND registered;
    if (registered == target) return true;
    RAWINPUTDEVICE mouse{1, 2, target ? 0u : RIDEV_REMOVE, target};
    if (!RegisterRawInputDevices(&mouse, 1, sizeof mouse)) return false;
    registered = target;
    return true;
}

static bool confineMouse(HWND window) {
    RECT r;
    if (!GetClientRect(window, &r) || IsRectEmpty(&r)) return false;
    r = frameRect(r, width, height);
    MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&r), 2);
    if (relativeMouse) {
        POINT p;
        if (!GetCursorPos(&p)) return false;
        r.left = std::clamp(p.x, r.left, r.right - 1);
        r.top = std::clamp(p.y, r.top, r.bottom - 1);
        r.right = r.left + 1;
        r.bottom = r.top + 1;
    }
    return rawMouse(relativeMouse ? window : nullptr) && ClipCursor(&r);
}

static void releaseInput(HWND window) {
    if (captured != window) return;
    captured = nullptr;
    UnhookWindowsHookEx(keyboardHook);
    rawMouse(nullptr);
    ClipCursor(nullptr);
    if (GetCapture() == window) ReleaseCapture();
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    remoteCursor.update(window);
    wheelDelta = 0;
    for (int i = 0; i < 256; ++i) if (keys[i]) event(window, 3, keys[i] = false, i);
    for (int i = 1; i <= 3; ++i) if (buttons[i]) event(window, 2, buttons[i] = false, i);
}

static void captureInput(HWND window) {
    SetFocus(window);
    if (GetForegroundWindow() != window) return;
    keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, captureKeyboard, GetModuleHandleW(nullptr), 0);
    if (!keyboardHook) return;
    captured = window;
    SetCapture(window);
    if (GetCapture() != window || !confineMouse(window)) releaseInput(window);
    else {
        SetCursor(nullptr);
        remoteCursor.update(window);
    }
}

static void setMouseMode(HWND window, UINT mode, bool initial = false) {
    CheckMenuRadioItem(GetSystemMenu(window, FALSE), absoluteMode, relativeMode, mode, MF_BYCOMMAND);
    bool relative = mode == relativeMode;
    if (relativeMouse == relative) return;
    relativeMouse = relative;
    if (initial) return;
    remoteCursor.clear();
    event(window, 5, relativeMouse, 0);
    if (captured == window && !confineMouse(window)) releaseInput(window);
}

struct WindowShape {
    int borderW, borderH;

    WindowShape() {
        RECT frame{};
        AdjustWindowRectEx(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0);
        borderW = frame.right - frame.left;
        borderH = frame.bottom - frame.top;
    }

    SIZE fit(int w, int h) const {
        auto [cw, ch] = fitFrame(w - borderW, h - borderH, width, height);
        return {cw + borderW, ch + borderH};
    }

    void resize(RECT &r, WPARAM edge, const RECT &start) const {
        int w = r.right - r.left, h = r.bottom - r.top;
        bool vertical = edge == WMSZ_TOP || edge == WMSZ_BOTTOM;
        if (edge != WMSZ_LEFT && edge != WMSZ_RIGHT && !vertical) {
            int dx = std::abs(w - (start.right - start.left));
            int dy = std::abs(h - (start.bottom - start.top));
            vertical = dy * width > dx * height;
        }
        int minW = std::max(1, GetSystemMetrics(SM_CXMINTRACK) - borderW);
        int minH = std::max(1, GetSystemMetrics(SM_CYMINTRACK) - borderH);
        if (vertical) {
            h = std::max({h - borderH, minH, (minW * height + width - 1) / width});
            w = MulDiv(h, width, height);
        } else {
            w = std::max({w - borderW, minW, (minH * width + height - 1) / height});
            h = MulDiv(w, height, width);
        }
        SIZE s{w + borderW, h + borderH};
        if (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT)
            r.left = r.right - s.cx;
        else r.right = r.left + s.cx;
        if (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT)
            r.top = r.bottom - s.cy;
        else r.bottom = r.top + s.cy;
    }
};

static MONITORINFO windowMonitor(HWND window) {
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
    return monitor;
}

static void setOriginalSize(HWND window) {
    RECT work = windowMonitor(window).rcWork;
    int availableW = work.right - work.left, availableH = work.bottom - work.top;
    WindowShape shape;
    SIZE initial = shape.fit(std::min(availableW, width + shape.borderW),
                             std::min(availableH, height + shape.borderH));
    if (IsZoomed(window) || IsIconic(window)) ShowWindow(window, SW_RESTORE);
    SetWindowPos(window, nullptr, work.left + (availableW-initial.cx)/2,
                 work.top + (availableH-initial.cy)/2, initial.cx, initial.cy, SWP_NOZORDER);
}

static void layoutBar(HWND window);

static WINDOWPLACEMENT moveStart{};

static void toggleFullscreen(HWND window) {
    static WINDOWPLACEMENT saved{};
    releaseInput(window);
    LONG style = GetWindowLongW(window, GWL_STYLE);
    if (!fullscreen) {
        saved.length = sizeof(saved);
        if (moveStart.length) saved = moveStart;
        else if (!GetWindowPlacement(window, &saved)) return;
        saved.showCmd = SW_SHOWNORMAL;
        RECT r = windowMonitor(window).rcMonitor;
        fullscreen = true;
        SetWindowLongW(window, GWL_STYLE, (style & ~(WS_OVERLAPPEDWINDOW | WS_MAXIMIZE)) | WS_POPUP);
        SetWindowPos(window, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
    } else {
        fullscreen = false;
        SetWindowLongW(window, GWL_STYLE, (style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(window, &saved);
        SetWindowPos(window, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    layoutBar(window);
}

#include "connection_bar.h"

static LRESULT CALLBACK procedure(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    static RECT resizeStart;
    static bool releasedChord, fullscreenKey;
    switch (msg) {
    case WM_SYSCOMMAND: {
        UINT id = UINT(wp) & 0xfff0;
        if (id == SC_MAXIMIZE && !IsIconic(window)) {
            if (!fullscreen) toggleFullscreen(window);
            return 0;
        }
        if (id == originalSize) {
            if (fullscreen) toggleFullscreen(window);
            setOriginalSize(window);
            return 0;
        }
        if (id == absoluteMode || id == relativeMode) {
            setMouseMode(window, id);
            return 0;
        }
        if (id < ttyBase || id >= ttyBase + 12 * 16) break;
        releaseInput(window);
        int index = (id - ttyBase) / 16;
        int fn = index < 10 ? 67 + index : 95 + index - 10;
        for (int key : {37, 64, fn}) event(window, 3, true, key);
        for (int key : {fn, 64, 37}) event(window, 3, false, key);
        return 0;
    }
    case WM_ENTERSIZEMOVE:
        GetWindowRect(window, &resizeStart);
        moveStart.length = sizeof(moveStart);
        if (!GetWindowPlacement(window, &moveStart)) moveStart.length = 0;
        break;
    case WM_EXITSIZEMOVE:
        moveStart.length = 0;
        break;
    case WM_SIZING:
        if (fullscreen) break;
        WindowShape().resize(*reinterpret_cast<RECT*>(lp), wp, resizeStart);
        return TRUE;
    case WM_WINDOWPOSCHANGING: {
        auto &pos = *reinterpret_cast<WINDOWPOS*>(lp);
        LRESULT result = DefWindowProcW(window, msg, wp, lp);
        if (fullscreen || IsZoomed(window) || IsIconic(window) ||
            (pos.flags & SWP_NOSIZE) || pos.cx <= 0 || pos.cy <= 0)
            return result;
        // 系统贴靠不会经过 WM_SIZING。
        SIZE s = WindowShape().fit(pos.cx, pos.cy);
        if (!(pos.flags & SWP_NOMOVE)) {
            pos.x += (pos.cx-s.cx)/2;
            pos.y += (pos.cy-s.cy)/2;
        }
        pos.cx = s.cx;
        pos.cy = s.cy;
        return result;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        auto dc = BeginPaint(window, &ps);
        RECT r;
        GetClientRect(window, &r);
        std::unique_lock guard(frameLock);
        const auto pts = current.pts;
        bool presented = false;
        if ((current.gpu || !current.pixels.empty()) && !IsRectEmpty(&r)) {
            RECT target = frameRect(r, current.w, current.h);
            if (current.gpu) {
                auto frame = current.gpu;
                guard.unlock();
                if (!decoder->video.present(window, frame.get(), target, r, presented))
                    PostMessageW(window, streamEnd, 0, 0);
            } else {
                BITMAPINFO info{};
                auto &header = info.bmiHeader;
                header.biSize = sizeof(header);
                header.biWidth = current.w;
                header.biHeight = -current.h;
                header.biPlanes = 1;
                header.biBitCount = 32;
                int w = target.right - target.left, h = target.bottom - target.top;
                int lines = StretchDIBits(dc, target.left, target.top, w, h, 0, 0, current.w, current.h,
                              current.pixels.data(), &info, DIB_RGB_COLORS, SRCCOPY);
                presented = lines > 0;
                if (w != r.right || h != r.bottom) {
                    ExcludeClipRect(dc, target.left, target.top, target.right, target.bottom);
                    FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
                }
            }
        }
        EndPaint(window, &ps);
        if (presented) videoClock.update(pts);
        return 0;
    }
    case capturedKey:
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        UINT action = msg == capturedKey ? UINT(wp) : msg;
        int key = keycode(lp);
        bool down = action == WM_KEYDOWN || action == WM_SYSKEYDOWN;
        bool ctrl = key == 37 || key == 105;
        bool alt = key == 64 || key == 108;
        // 捕获期间钩子吞掉了 Ctrl 和 Alt 的按下消息，释放键鼠后仍需识别随后的 F11。
        if (!down && (ctrl || alt)) releasedChord = false;
        if (msg == capturedKey ? key == 95 : wp == VK_F11) {
            if (fullscreenKey) {
                if (!down) fullscreenKey = false;
                return 0;
            }
            if (down && (releasedChord || (GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) < 0))) {
                fullscreenKey = true;
                toggleFullscreen(window);
                return 0;
            }
        }
        if (captured != window) break;
        if (down && ((ctrl && (keys[64] || keys[108])) || (alt && (keys[37] || keys[105])))) {
            releasedChord = true;
            releaseInput(window);
            return 0;
        }
        if (key && keys[key] != down) event(window, 3, keys[key] = down, key);
        return 0;
    }
    case WM_INPUT: {
        if (captured == window && relativeMouse && GET_RAWINPUT_CODE_WPARAM(wp) == RIM_INPUT) {
            RAWINPUT raw{};
            UINT size = sizeof raw;
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &raw, &size,
                                sizeof(RAWINPUTHEADER)) == sizeof raw && raw.header.dwType == RIM_TYPEMOUSE)
                relativeMotion(window, raw.data.mouse);
        }
        break;
    }
    case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP: {
        bool down = msg == WM_LBUTTONDOWN || msg == WM_MBUTTONDOWN || msg == WM_RBUTTONDOWN;
        if (msg == WM_MOUSEMOVE && captured == window && relativeMouse) return 0;
        if (fullscreen && msg == WM_MOUSEMOVE && !buttons[1] && !buttons[2] && !buttons[3] &&
            revealBar(window, {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) return 0;
        if (!captured && down) captureInput(window);
        if (captured != window) return 0;
        if (!relativeMouse) {
            RECT r;
            GetClientRect(window, &r);
            POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (IsRectEmpty(&r)) return 0;
            r = frameRect(r, width, height);
            remoteCursor.moveLocal(window, p, r);
            int w = r.right - r.left, h = r.bottom - r.top;
            event(window, 1, false,
                  MulDiv(std::clamp<int>(p.x - r.left, 0, w-1), width-1, std::max(1, w-1)),
                  MulDiv(std::clamp<int>(p.y - r.top, 0, h-1), height-1, std::max(1, h-1)));
        }
        if (msg != WM_MOUSEMOVE) {
            int button = msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP ? 1 :
                         msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP ? 2 : 3;
            event(window, 2, buttons[button] = down, button);
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        if (captured != window) return 0;
        wheelDelta += GET_WHEEL_DELTA_WPARAM(wp);
        while (abs(wheelDelta) >= WHEEL_DELTA) {
            int button = wheelDelta > 0 ? 4 : 5;
            wheelDelta += wheelDelta > 0 ? -WHEEL_DELTA : WHEEL_DELTA;
            event(window, 2, true, button);
            event(window, 2, false, button);
        }
        return 0;
    }
    case inputReady:
        if (wp != conn || inputFailed) return 0;
        if (WSAGETSELECTERROR(lp)) failInput(window);
        else while (!pendingInput.empty() && sendInput(window, pendingInput.front()))
            pendingInput.pop_front();
        return 0;
    case cursorChanged:
        remoteCursor.refresh(window);
        return 0;
    case WM_SETCURSOR:
        if (captured != window) break;
        SetCursor(nullptr);
        return TRUE;
    case WM_SIZE:
        // Windows 贴靠最大化时可能直接调整窗口，跳过 SC_MAXIMIZE。
        if (wp == SIZE_MAXIMIZED && !fullscreen) {
            toggleFullscreen(window);
            return 0;
        }
        [[fallthrough]];
    case WM_MOVE:
        layoutBar(window);
        if (captured == window && (IsIconic(window) || !confineMouse(window))) releaseInput(window);
        if (msg == WM_SIZE || captured == window) remoteCursor.update(window);
        break;
    case WM_KILLFOCUS:
        releasedChord = fullscreenKey = false;
        [[fallthrough]];
    case WM_CAPTURECHANGED: case WM_CANCELMODE:
        releaseInput(window);
        break;
    case WM_CLOSE: case streamEnd: case WM_DESTROY:
        remoteCursor.close();
        releaseInput(window);
        if (msg == WM_DESTROY) break;
        PostQuitMessage(msg == streamEnd);
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

static void setupSystemMenu(HWND window) {
    HMENU menu = GetSystemMenu(window, FALSE);
    InsertMenuW(menu, SC_CLOSE, MF_BYCOMMAND | MF_STRING, originalSize, L"恢复原始大小");
    HMENU modes = CreatePopupMenu();
    AppendMenuW(modes, MF_STRING, absoluteMode, L"绝对模式");
    AppendMenuW(modes, MF_STRING, relativeMode, L"相对模式");
    InsertMenuW(menu, SC_CLOSE, MF_BYCOMMAND | MF_POPUP, reinterpret_cast<UINT_PTR>(modes), L"鼠标模式");
    setMouseMode(window, wan ? absoluteMode : relativeMode, true);
    HMENU terminals = CreatePopupMenu();
    for (int i = 0; i < 12; ++i) {
        wchar_t label[16];
        swprintf(label, std::size(label), L"TTY %d", i + 1);
        AppendMenuW(terminals, MF_STRING, ttyBase + i * 16, label);
    }
    InsertMenuW(menu, SC_CLOSE, MF_BYCOMMAND | MF_POPUP,
                reinterpret_cast<UINT_PTR>(terminals), L"切换虚拟终端");
}

static int display(bool startFullscreen, const wchar_t *board, std::thread &reader) {
    WNDCLASSW wc{};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpfnWndProc = procedure;
    wc.lpszClassName = L"K3Remote";
    if (!RegisterClassW(&wc)) return 1;
    HWND window = CreateWindowW(wc.lpszClassName, L"K3 远程桌面", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, nullptr, nullptr, wc.hInstance, nullptr);
    if (!window) return 1;
    if (wan && WSAAsyncSelect(conn, window, inputReady, FD_WRITE)) {
        DestroyWindow(window);
        return 1;
    }
    connectionBar = createConnectionBar(window);
    if (!connectionBar) {
        DestroyWindow(window);
        return 1;
    }
    SetWindowTextW(connectionBar, board);
    setupSystemMenu(window);
    setOriginalSize(window);
    ShowWindow(window, SW_SHOW);
    if (startFullscreen) toggleFullscreen(window);
    remoteCursor.refresh(window, true);
    reader = std::thread([window] {
        Frame frame;
        while (decoder->readFrame(frame)) {
            {
                std::lock_guard guard(frameLock);
                std::swap(frame, current);
            }
            InvalidateRect(window, nullptr, FALSE);
        }
        PostMessageW(window, streamEnd, 0, 0);
    });
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
    DestroyWindow(window);
    return int(msg.wParam);
}

static std::wstring previewAddress(const std::wstring &board) {
    std::atomic_bool cancel{};
    std::wstring log;
    return resolveBoard(board, cancel, log, 1000);
}

static void closeStreams() {
    for (auto socket : {conn, sound, datagram})
        if (socket != INVALID_SOCKET) closesocket(socket);
    conn = sound = datagram = INVALID_SOCKET;
    current = {};
    decoder.reset();
}

static bool prepareSession(const Settings &s, std::atomic_bool &cancel, std::wstring &error,
                           std::wstring &log, std::function<void(std::wstring)> progress) {
    progress(L"正在解析设备地址…");
    auto ip = resolveBoard(s.board, cancel, log);
    if (ip.empty()) {
        if (!cancel) error = L"无法获取设备的 IPv4 地址。";
        return false;
    }
    progress(L"正在启动板端服务…");
    if (!startService(s, ip, cancel, log, error)) return false;
    progress(L"正在连接视频和音频…");
    startupCancel = &cancel;
    if (!connectTo(conn, ip.c_str(), L"5733") || !connectTo(sound, ip.c_str(), L"5733")) {
        error = L"无法连接板端的 TCP 5733 端口。";
    } else if (!handshake()) {
        error = L"握手失败，请检查板端协议版本。";
    } else {
        progress(L"正在解码首帧…");
        if (!decoder.emplace().start(true)) error = L"无法初始化视频解码器。";
        else if (!decoder->readFrame(current)) error = s.udp ?
            L"无法接收或解码首帧，请检查 UDP 5733 是否可达。" : L"无法接收或解码首帧。";
    }
    startupCancel = nullptr;
    if (error.empty() && !cancel) return true;
    if (cancel) error.clear();
    closeStreams();
    progress(L"正在停止板端服务…");
    if (!stopService(s.board, log)) error = L"无法确认板端服务已停止。";
    return false;
}

#include "launcher.h"

int wmain(int argc, wchar_t **argv) {
    bool gui = argc == 1;
    if (!gui) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            if (_fileno(stdout) < 0) freopen("CONOUT$", "w", stdout);
            if (_fileno(stderr) < 0) freopen("CONOUT$", "w", stderr);
        }
        SetConsoleOutputCP(CP_UTF8);
    }
    bool test = argc > 1 && !wcscmp(argv[argc-1], L"--test");
    if (test) --argc;
    if (!gui && (argc < 2 || argc > 3)) {
        fprintf(stderr, "用法：K3Remote.exe 主机 [端口] [--test]\n");
        return 1;
    }
    SetProcessDPIAware();
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2,2), &wsa)) {
        if (gui) MessageBoxW(nullptr, L"无法初始化网络。", L"K3 远程显示器", MB_ICONERROR);
        else fprintf(stderr, "无法初始化网络。\n");
        return 1;
    }
    Settings settings;
    if (gui) {
        if (!showLauncher(settings)) {
            WSACleanup();
            return 0;
        }
        saveSettings(settings);
    } else {
        auto port = argc == 3 ? argv[2] : L"5733";
        if (!connectTo(conn, argv[1], port) || !connectTo(sound, argv[1], port) || !handshake()) {
            fprintf(stderr, "连接失败或服务端协议不匹配。\n");
            return 1;
        }
        if (!decoder.emplace().start(!test)) {
            fprintf(stderr, "无法初始化 %s 解码器。\n", avcodec_get_name(codecId));
            return 1;
        }
    }
    std::thread reader, audio, cursors;
    int result;
    if (test) {
        Frame frame;
        result = decoder->readFrame(frame) ? 0 : 1;
        if (!result) printf("已解码 %s %d x %d，%zu 字节。\n",
                            avcodec_get_name(codecId), frame.w, frame.h, frame.pixels.size());
    } else {
        audio = std::thread(playAudio, sound, std::cref(videoClock.offsetUs), wan);
        if (datagram != INVALID_SOCKET) cursors = std::thread(receiveCursors, sound);
        result = display(settings.fullscreen, gui ? settings.board.c_str() : argv[1], reader);
    }
    closing = true;
    shutdown(conn, SD_BOTH);
    shutdown(sound, SD_BOTH);
    if (audio.joinable()) audio.join();
    if (cursors.joinable()) cursors.join();
    if (reader.joinable()) reader.join();
    closeStreams();
    WSACleanup();
    if (gui) {
        std::wstring log;
        if (!settings.wan && !stopService(settings.board, log)) {
            MessageBoxW(nullptr, log.c_str(), L"K3 远程显示器", MB_ICONWARNING);
            return 1;
        }
        if (result) MessageBoxW(nullptr, L"视频流中断或解码失败。", L"K3 远程显示器", MB_ICONERROR);
    } else if (result) fprintf(stderr, "视频流中断或解码失败。\n");
    return result;
}
