#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windowsx.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <mutex>
#include <numeric>
#include <thread>
#include <vector>

using Byte = unsigned char;
static SOCKET conn = INVALID_SOCKET;
static int width, height;
static std::vector<Byte> pixels;
static std::mutex frameLock;
static bool keys[256], buttons[4];
static HWND captured;
static HHOOK keyboardHook;
static int wheelDelta;
static constexpr UINT streamEnd = WM_APP + 1;
static constexpr UINT capturedKey = WM_APP + 2;
static constexpr UINT ttyBase = 0x1000;

static bool connectTo(const wchar_t *host, const wchar_t *port) {
    ADDRINFOW hints{}, *list;
    hints.ai_socktype = SOCK_STREAM;
    if (GetAddrInfoW(host, port, &hints, &list)) return false;
    for (auto p = list; p; p = p->ai_next) {
        conn = WSASocketW(p->ai_family, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
        if (conn == INVALID_SOCKET) continue;
        if (!connect(conn, p->ai_addr, int(p->ai_addrlen))) break;
        closesocket(conn);
        conn = INVALID_SOCKET;
    }
    FreeAddrInfoW(list);
    if (conn == INVALID_SOCKET) return false;
    int timeout = 10000, enabled = 1;
    setsockopt(conn, SOL_SOCKET, SO_RCVTIMEO, (char*)&timeout, sizeof(timeout));
    setsockopt(conn, SOL_SOCKET, SO_SNDTIMEO, (char*)&timeout, sizeof(timeout));
    setsockopt(conn, IPPROTO_TCP, TCP_NODELAY, (char*)&enabled, sizeof(enabled));
    Byte hdr[8];
    for (int n = 0; n < 8;) {
        int count = recv(conn, (char*)hdr + n, 8 - n, 0);
        if (count <= 0) return false;
        n += count;
    }
    width = hdr[4] * 256 + hdr[5];
    height = hdr[6] * 256 + hdr[7];
    return !memcmp(hdr, "K3R1", 4) && width && height && width <= 8192 && height <= 8192;
}

struct Decoder {
    HANDLE input{}, output{}, process{};
    bool start() {
        SECURITY_ATTRIBUTES attr{sizeof(attr), nullptr, TRUE};
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
        if (!CreatePipe(&si.hStdInput, &input, &attr, 65536) ||
            !CreatePipe(&output, &si.hStdOutput, &attr, 65536) ||
            !SetHandleInformation(input, HANDLE_FLAG_INHERIT, 0) ||
            !SetHandleInformation(output, HANDLE_FLAG_INHERIT, 0)) return false;
        wchar_t cmd[512];
        swprintf(cmd, std::size(cmd),
            L"ffmpeg.exe -hide_banner -loglevel error -probesize 32 -analyzeduration 1 "
            L"-flags low_delay -threads 1 -f h264 -i pipe:0 -vf scale=%d:%d:flags=fast_bilinear "
            L"-fps_mode passthrough -pix_fmt bgra -c:v rawvideo -threads 1 -f rawvideo pipe:1",
            width, height);
        PROCESS_INFORMATION pi{};
        BOOL ok = CreateProcessW(nullptr, cmd, nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                 nullptr, nullptr, &si, &pi);
        CloseHandle(si.hStdInput);
        CloseHandle(si.hStdOutput);
        if (!ok) return false;
        CloseHandle(pi.hThread);
        process = pi.hProcess;
        return true;
    }
    void feed() {
        char data[65536];
        for (;;) {
            int n = recv(conn, data, sizeof(data), 0);
            if (n <= 0) break;
            DWORD written;
            if (!WriteFile(input, data, n, &written, nullptr) || written != DWORD(n)) break;
        }
        CloseHandle(input);
    }
    bool readFrame(std::vector<Byte>& frame) {
        for (size_t n = 0; n < frame.size();) {
            DWORD count;
            if (!ReadFile(output, frame.data() + n, DWORD(frame.size() - n), &count, nullptr) || !count)
                return false;
            n += count;
        }
        return true;
    }
};

static void event(HWND window, Byte type, bool down, int x, int y = 0) {
    Byte data[]{type, Byte(down), Byte(x >> 8), Byte(x), Byte(y >> 8), Byte(y), 0, 0};
    for (int i = 0; i < 8;) {
        int sent = send(conn, (char*)data + i, 8 - i, 0);
        if (sent <= 0) {
            PostMessageW(window, streamEnd, 0, 0);
            return;
        }
        i += sent;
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

static bool confineMouse(HWND window) {
    RECT r;
    if (!GetClientRect(window, &r) || IsRectEmpty(&r)) return false;
    MapWindowPoints(window, nullptr, reinterpret_cast<POINT*>(&r), 2);
    return ClipCursor(&r);
}

static void releaseInput(HWND window) {
    if (captured != window) return;
    captured = nullptr;
    UnhookWindowsHookEx(keyboardHook);
    ClipCursor(nullptr);
    if (GetCapture() == window) ReleaseCapture();
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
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
    else SetCursor(nullptr);
}

struct WindowShape {
    int unitW, unitH, borderW, borderH;

    WindowShape() {
        int divisor = std::gcd(width, height);
        unitW = width / divisor;
        unitH = height / divisor;
        RECT frame{};
        AdjustWindowRectEx(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0);
        borderW = frame.right - frame.left;
        borderH = frame.bottom - frame.top;
    }

    SIZE size(int units) const {
        return {units * unitW + borderW, units * unitH + borderH};
    }

    SIZE fit(int w, int h) const {
        return size(std::max(1, std::min((w-borderW)/unitW, (h-borderH)/unitH)));
    }

    void resize(RECT &r, WPARAM edge, const RECT &start) const {
        int w = r.right - r.left, h = r.bottom - r.top;
        bool vertical = edge == WMSZ_TOP || edge == WMSZ_BOTTOM;
        if (edge != WMSZ_LEFT && edge != WMSZ_RIGHT && !vertical) {
            int dx = std::abs(w - (start.right - start.left));
            int dy = std::abs(h - (start.bottom - start.top));
            vertical = dy * unitW > dx * unitH;
        }
        int units = vertical ? (h-borderH+unitH/2)/unitH : (w-borderW+unitW/2)/unitW;
        int minW = GetSystemMetrics(SM_CXMINTRACK) - borderW;
        int minH = GetSystemMetrics(SM_CYMINTRACK) - borderH;
        SIZE s = size(std::max({units, (minW+unitW-1)/unitW, (minH+unitH-1)/unitH}));
        if (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT)
            r.left = r.right - s.cx;
        else r.right = r.left + s.cx;
        if (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT)
            r.top = r.bottom - s.cy;
        else r.bottom = r.top + s.cy;
    }
};

static RECT workArea(HWND window) {
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
    return monitor.rcWork;
}

static LRESULT CALLBACK procedure(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    static RECT resizeStart;
    switch (msg) {
    case WM_SYSCOMMAND: {
        UINT id = UINT(wp) & 0xfff0;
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
        break;
    case WM_SIZING:
        WindowShape().resize(*reinterpret_cast<RECT*>(lp), wp, resizeStart);
        return TRUE;
    case WM_WINDOWPOSCHANGING: {
        auto &pos = *reinterpret_cast<WINDOWPOS*>(lp);
        LRESULT result = DefWindowProcW(window, msg, wp, lp);
        if ((pos.flags & SWP_NOSIZE) || IsIconic(window) || pos.cx <= 0 || pos.cy <= 0)
            return result;
        // 最大化和系统贴靠不会经过 WM_SIZING。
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
        BITMAPINFO info{};
        auto &header = info.bmiHeader;
        header.biSize = sizeof(header);
        header.biWidth = width;
        header.biHeight = -height;
        header.biPlanes = 1;
        header.biBitCount = 32;
        std::lock_guard guard(frameLock);
        if (!pixels.empty())
            StretchDIBits(dc, r.left, r.top, r.right-r.left, r.bottom-r.top,
                          0, 0, width, height, pixels.data(), &info, DIB_RGB_COLORS, SRCCOPY);
        EndPaint(window, &ps);
        return 0;
    }
    case capturedKey:
        if (captured != window) return 0;
        msg = UINT(wp);
        [[fallthrough]];
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        if (captured != window) break;
        int key = keycode(lp);
        bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
        bool ctrl = key == 37 || key == 105;
        bool alt = key == 64 || key == 108;
        if (down && ((ctrl && (keys[64] || keys[108])) || (alt && (keys[37] || keys[105])))) {
            releaseInput(window);
            return 0;
        }
        if (key && keys[key] != down) event(window, 3, keys[key] = down, key);
        return 0;
    }
    case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP: {
        bool down = msg == WM_LBUTTONDOWN || msg == WM_MBUTTONDOWN || msg == WM_RBUTTONDOWN;
        if (!captured && down) captureInput(window);
        if (captured != window) return 0;
        RECT r;
        GetClientRect(window, &r);
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (IsRectEmpty(&r)) return 0;
        event(window, 1, false,
              MulDiv(std::clamp<LONG>(p.x, 0, r.right-1), width-1, std::max<LONG>(1, r.right-1)),
              MulDiv(std::clamp<LONG>(p.y, 0, r.bottom-1), height-1, std::max<LONG>(1, r.bottom-1)));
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
    case WM_SETCURSOR:
        if (captured != window) break;
        SetCursor(nullptr);
        return TRUE;
    case WM_MOVE: case WM_SIZE:
        if (captured == window && (IsIconic(window) || !confineMouse(window))) releaseInput(window);
        break;
    case WM_KILLFOCUS: case WM_CAPTURECHANGED: case WM_CANCELMODE: case WM_DESTROY:
        releaseInput(window);
        break;
    case WM_CLOSE: case streamEnd:
        releaseInput(window);
        PostQuitMessage(msg == streamEnd);
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

static int display(Decoder &decoder, size_t size, std::thread &reader) {
    SetProcessDPIAware();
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
    HMENU terminals = CreatePopupMenu();
    for (int i = 0; i < 12; ++i) {
        wchar_t label[16];
        swprintf(label, std::size(label), L"TTY %d", i + 1);
        AppendMenuW(terminals, MF_STRING, ttyBase + i * 16, label);
    }
    InsertMenuW(GetSystemMenu(window, FALSE), SC_CLOSE, MF_BYCOMMAND | MF_POPUP,
                reinterpret_cast<UINT_PTR>(terminals), L"切换虚拟终端");
    RECT work = workArea(window);
    int availableW = work.right - work.left, availableH = work.bottom - work.top;
    WindowShape shape;
    SIZE initial = shape.fit(std::min(availableW, width + shape.borderW),
                             std::min(availableH, height + shape.borderH));
    SetWindowPos(window, nullptr, work.left + (availableW-initial.cx)/2,
                 work.top + (availableH-initial.cy)/2, initial.cx, initial.cy, SWP_NOZORDER);
    ShowWindow(window, SW_SHOW);
    reader = std::thread([window, size, &decoder] {
        std::vector<Byte> frame(size);
        while (decoder.readFrame(frame)) {
            {
                std::lock_guard guard(frameLock);
                frame.swap(pixels);
            }
            frame.resize(size);
            InvalidateRect(window, nullptr, FALSE);
        }
        PostMessageW(window, streamEnd, 0, 0);
    });
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
    DestroyWindow(window);
    return int(msg.wParam);
}

int wmain(int argc, wchar_t **argv) {
    SetConsoleOutputCP(CP_UTF8);
    bool test = argc > 1 && !wcscmp(argv[argc-1], L"--test");
    if (test) --argc;
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "用法：K3Remote.exe 主机 [端口] [--test]\n");
        return 1;
    }
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2,2), &wsa) || !connectTo(argv[1], argc == 3 ? argv[2] : L"5733")) {
        fprintf(stderr, "连接失败或服务端协议不匹配。\n");
        return 1;
    }
    Decoder decoder;
    if (!decoder.start()) {
        fprintf(stderr, "无法启动解码器，请确认 ffmpeg.exe 在 PATH 中。\n");
        return 1;
    }
    std::thread writer([&] { decoder.feed(); });
    std::thread reader;
    size_t size = size_t(width) * height * 4;
    int result;
    if (test) {
        std::vector<Byte> frame(size);
        result = decoder.readFrame(frame) ? 0 : 1;
        if (!result) printf("已解码 %d x %d，%zu 字节。\n", width, height, size);
    } else result = display(decoder, size, reader);
    shutdown(conn, SD_BOTH);
    TerminateProcess(decoder.process, 0);
    if (reader.joinable()) reader.join();
    writer.join();
    CloseHandle(decoder.output);
    CloseHandle(decoder.process);
    closesocket(conn);
    WSACleanup();
    if (result) fprintf(stderr, "视频流中断或解码失败。\n");
    return result;
}
