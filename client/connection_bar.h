#pragma once

#include <dwmapi.h>

static HWND connectionBar;
static int barDpi, barLeft = -1;
static bool pinned = true;

static int barPx(int n) { return MulDiv(n, barDpi, 96); }

static void layoutBar(HWND window) {
    if (!connectionBar || !IsWindowVisible(window)) return;
    KillTimer(connectionBar, 1);
    if (IsIconic(window)) {
        ShowWindow(connectionBar, SW_HIDE);
        return;
    }
    int x, y, w, h;
    if (fullscreen) {
        RECT r = windowMonitor(window).rcMonitor;
        int available = r.right - r.left;
        w = std::min(available, barPx(520));
        h = barPx(34);
        if (barLeft < 0) barLeft = (available - w) / 2;
        barLeft = std::clamp(barLeft, 0, available - w);
        x = r.left + barLeft;
        y = r.top;
        if (!pinned) SetTimer(connectionBar, 1, 1200, nullptr);
    } else {
        RECT r;
        GetWindowRect(window, &r);
        POINT client{};
        ClientToScreen(window, &client);
        RECT buttonsRect{};
        if (FAILED(DwmGetWindowAttribute(window, DWMWA_CAPTION_BUTTON_BOUNDS,
                                         &buttonsRect, sizeof(buttonsRect))) || IsRectEmpty(&buttonsRect))
            buttonsRect.left = r.right - r.left - (client.x - r.left) - barPx(138);
        w = std::min<LONG>(barPx(44), r.left + buttonsRect.left - client.x - barPx(24));
        x = r.left + buttonsRect.left - w;
        y = std::max<LONG>(r.top + buttonsRect.top, client.y - barPx(30));
        if (IsZoomed(window)) y = std::max<LONG>(y, windowMonitor(window).rcWork.top);
        h = client.y - y;
        if (w < barPx(18) || h <= 0) {
            ShowWindow(connectionBar, SW_HIDE);
            return;
        }
    }
    SetWindowPos(connectionBar, nullptr, x, y, w, h, SWP_NOACTIVATE | SWP_NOZORDER | SWP_SHOWWINDOW);
    InvalidateRect(connectionBar, nullptr, FALSE);
}

// 捕获时鼠标消息交给主窗口，黑边还可能使指针无法到达屏幕顶端。
static bool revealBar(HWND window, POINT p) {
    RECT bar;
    GetWindowRect(connectionBar, &bar);
    MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&bar), 2);
    if (p.x < bar.left || p.x >= bar.right) return false;
    RECT client;
    GetClientRect(window, &client);
    int top = captured ? frameRect(client, width, height).top : 0;
    if (p.y != top && !(IsWindowVisible(connectionBar) && PtInRect(&bar, p))) return false;
    releaseInput(window);
    layoutBar(window);
    return true;
}

enum class BarPart { none, title, pin, minimize, restore, close, expand };

static RECT partRect(BarPart part, RECT r) {
    int w = barPx(44);
    switch (part) {
    case BarPart::pin: r.right = w; break;
    case BarPart::title: r.left = w; r.right -= 3*w; break;
    case BarPart::minimize: r.left = r.right - 3*w; r.right -= 2*w; break;
    case BarPart::restore: r.left = r.right - 2*w; r.right -= w; break;
    case BarPart::close: r.left = r.right - w; break;
    default: break;
    }
    return r;
}

static BarPart barHit(RECT r, POINT p) {
    if (!PtInRect(&r, p)) return BarPart::none;
    if (!fullscreen) return BarPart::expand;
    for (auto part : {BarPart::pin, BarPart::minimize, BarPart::restore, BarPart::close}) {
        RECT hit = partRect(part, r);
        if (PtInRect(&hit, p)) return part;
    }
    return BarPart::title;
}

static void paintBar(HWND bar, RECT r, BarPart hover) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(bar, &ps);
    auto fill = [&](RECT area, COLORREF color) {
        SetDCBrushColor(dc, color);
        FillRect(dc, &area, (HBRUSH)GetStockObject(DC_BRUSH));
    };
    fill(r, fullscreen ? RGB(0,91,159) : RGB(230,242,252));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fullscreen ? RGB(255,255,255) : RGB(0,91,159));
    auto draw = [&](BarPart part, const wchar_t *text, const wchar_t *face, int size) {
        RECT area = partRect(part, r);
        if (part == hover && part != BarPart::title)
            fill(area, part == BarPart::close ? RGB(196,43,28) :
                       fullscreen ? RGB(36,126,191) : RGB(195,226,250));
        HFONT font = CreateFontW(-barPx(size), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, face);
        auto old = SelectObject(dc, font);
        DrawTextW(dc, text, -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(dc, old);
        DeleteObject(font);
    };
    constexpr auto icons = L"Segoe MDL2 Assets";
    if (fullscreen) {
        wchar_t board[256]{};
        GetWindowTextW(bar, board, std::size(board));
        draw(BarPart::title, board, L"Segoe UI", 14);
        draw(BarPart::pin, pinned ? L"\uE77A" : L"\uE718", icons, 15);
        draw(BarPart::minimize, L"\uE921", icons, 11);
        draw(BarPart::restore, L"\uE923", icons, 11);
        draw(BarPart::close, L"\uE8BB", icons, 11);
    } else draw(BarPart::expand, L"\uE740", icons, 15);
    EndPaint(bar, &ps);
}

static LRESULT CALLBACK barProcedure(HWND bar, UINT msg, WPARAM wp, LPARAM lp) {
    static BarPart hover, pressed;
    static POINT anchor;
    HWND window = GetWindow(bar, GW_OWNER);
    RECT r;
    GetClientRect(bar, &r);
    POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_PAINT:
        paintBar(bar, r, hover);
        return 0;
    case WM_TIMER: {
        POINT cursor;
        GetCursorPos(&cursor);
        ScreenToClient(bar, &cursor);
        if (fullscreen && !pinned && GetCapture() != bar && !PtInRect(&r, cursor)) {
            KillTimer(bar, 1);
            ShowWindow(bar, SW_HIDE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        hover = BarPart::none;
        InvalidateRect(bar, nullptr, FALSE);
        if (fullscreen && !pinned) SetTimer(bar, 1, 800, nullptr);
        return 0;
    case WM_MOUSEMOVE:
        if (pressed == BarPart::title) {
            if (p.y - anchor.y >= barPx(24)) {
                ClientToScreen(bar, &p);
                ReleaseCapture();
                toggleFullscreen(window);
                if (IsZoomed(window)) ShowWindow(window, SW_RESTORE);
                GetWindowRect(window, &r);
                SetWindowPos(window, nullptr, p.x - (r.right-r.left)/2, p.y - barPx(16),
                             0, 0, SWP_NOSIZE | SWP_NOZORDER);
                if (GetAsyncKeyState(VK_LBUTTON) < 0)
                    PostMessageW(window, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(p.x, p.y));
            } else {
                barLeft = std::max<int>(0, barLeft + p.x - anchor.x);
                layoutBar(window);
            }
            return 0;
        }
        if (auto part = barHit(r, p); hover != part) {
            hover = part;
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, bar, 0};
            TrackMouseEvent(&track);
            InvalidateRect(bar, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
        SetForegroundWindow(window);
        anchor = p;
        pressed = barHit(r, p);
        SetCapture(bar);
        return 0;
    case WM_CAPTURECHANGED:
        pressed = BarPart::none;
        return 0;
    case WM_LBUTTONUP: {
        auto action = pressed;
        ReleaseCapture();
        if (action != barHit(r, p)) return 0;
        switch (action) {
        case BarPart::pin:
            pinned = !pinned;
            layoutBar(window);
            break;
        case BarPart::minimize: ShowWindow(window, SW_MINIMIZE); break;
        case BarPart::restore: case BarPart::expand: toggleFullscreen(window); break;
        case BarPart::close: PostMessageW(window, WM_CLOSE, 0, 0); break;
        default: break;
        }
        return 0;
    }
    }
    return DefWindowProcW(bar, msg, wp, lp);
}

static HWND createConnectionBar(HWND window) {
    HDC dc = GetDC(window);
    barDpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(window, dc);
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = barProcedure;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"K3ConnectionBar";
    if (!RegisterClassW(&wc)) return nullptr;
    return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, nullptr,
        WS_POPUP, 0, 0, 0, 0, window, nullptr, wc.hInstance, nullptr);
}
